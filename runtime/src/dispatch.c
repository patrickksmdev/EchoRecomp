#include "hle.h"
#include <string.h>
#include <time.h>

int niagara_vm_dispatch(Cpu *c, uint64_t entry_pc);

extern const HleImplEntry __start_hle_impls[] __attribute__((weak));
extern const HleImplEntry __stop_hle_impls[] __attribute__((weak));

typedef struct {
    const uint64_t *addrs;
    const GuestFn *fns;
    uint64_t count, lo, hi;
} FnTable;

static FnTable tables[4];
static int ntables = 0;

#define MAX_HLE 4096
typedef struct {
    const char *name;
    HostFn fn;
} HleSlot;

static HleSlot hle_slots[MAX_HLE];
static int hle_count = 0;

volatile int g_fnprof = 0;
void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0) {
    (void)addr; (void)lr; (void)x0;
}

static __thread uint64_t unimpl_pc;
__thread Cpu *g_tls_cpu = NULL;
static int unimpl_counts[MAX_HLE];

static void hle_unimplemented(Cpu *c) {
    int i = (int)((unimpl_pc - HLE_BASE) / 16);
    if (i >= 0 && i < hle_count && unimpl_counts[i]++ < 5) {
        LOG("[hle] UNIMPLEMENTED %s (x0=0x%llx x1=0x%llx lr=0x%llx) -> 0\n",
            hle_slots[i].name, (unsigned long long)c->x[0],
            (unsigned long long)c->x[1], (unsigned long long)c->x[30]);
    }
    c->x[0] = 0;
}

HostFn hle_lookup_impl(const char *name) {
    if (!__start_hle_impls || !__stop_hle_impls) return NULL;
    const HleImplEntry *start = __start_hle_impls, *stop = __stop_hle_impls;
    __asm__("" : "+r"(start), "+r"(stop));
    for (const HleImplEntry *p = start; p < stop; p++) {
        if (p->name && !strcmp(p->name, name)) return p->fn;
    }
    return NULL;
}

uint64_t hle_register(const char *name, HostFn fn) {
    for (int i = 0; i < hle_count; i++) {
        if (!strcmp(hle_slots[i].name, name)) return HLE_BASE + 16ull * i;
    }
    if (hle_count == MAX_HLE) FATAL("too many HLE stubs\n");
    hle_slots[hle_count].name = strdup(name);
    hle_slots[hle_count].fn = fn ? fn : hle_unimplemented;
    return HLE_BASE + 16ull * hle_count++;
}

const char *hle_name_at(uint64_t pc) {
    if (pc < HLE_BASE || pc >= HLE_BASE + HLE_SIZE) return NULL;
    int i = (int)((pc - HLE_BASE) / 16);
    return i < hle_count ? hle_slots[i].name : NULL;
}

void dispatch_add_table(const uint64_t *addrs, const GuestFn *fns, uint64_t count) {
    if (ntables >= 4 || count == 0) return;
    tables[ntables++] = (FnTable){
        .addrs = addrs,
        .fns = fns,
        .count = count,
        .lo = addrs[0],
        .hi = addrs[count - 1],
    };
}

void dispatch_init(void) {
    LOG("[dispatch] initialized with %d tables\n", ntables);
}

GuestFn dispatch_lookup(uint64_t addr) {
    for (int t = 0; t < ntables; t++) {
        FnTable *tb = &tables[t];
        if (addr < tb->lo || addr > tb->hi) continue;
        uint64_t lo = 0, hi = tb->count;
        while (lo < hi) {
            uint64_t mid = lo + (hi - lo) / 2;
            if (tb->addrs[mid] < addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo < tb->count && tb->addrs[lo] == addr) return tb->fns[lo];
    }
    return NULL;
}

void rt_dispatch(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc >= HLE_BASE && pc < HLE_BASE + HLE_SIZE) {
        int i = (int)((pc - HLE_BASE) / 16);
        if (i >= 0 && i < hle_count) {
            unimpl_pc = pc;
            Cpu *prev_cpu = g_tls_cpu;
            g_tls_cpu = c;
            hle_slots[i].fn(c);
            g_tls_cpu = prev_cpu;
            return;
        }
    }
    // HLE movie::Decoder (subsdk0) via FFmpeg libavcodec (VP9)
    extern int hle_movie_dispatch(uint64_t pc, Cpu *c);
    if (hle_movie_dispatch(pc, c)) return;
    GuestFn fn = dispatch_lookup(pc);
    if (!fn && pc == 0x7106e59224ull) {
        uint64_t v = LD64(c->x[19] + 0xb0ull);
        c->x[8] = v;
        pc = (v == 0) ? 0x7106e59254ull : 0x7106e5922cull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106a6813cull) {
        uint32_t w8 = (uint32_t)c->x[8] + (uint32_t)c->x[20];
        c->x[0] = (uint64_t)w8;
        c->x[1] = 0xffffffff00000000ull;
        c->x[8] = (uint64_t)w8;
        c->x[20] = LD64(c->sp + 0x50ull);
        c->x[19] = LD64(c->sp + 0x58ull);
        c->x[22] = LD64(c->sp + 0x40ull);
        c->x[21] = LD64(c->sp + 0x48ull);
        c->x[24] = LD64(c->sp + 0x30ull);
        c->x[23] = LD64(c->sp + 0x38ull);
        c->x[26] = LD64(c->sp + 0x20ull);
        c->x[25] = LD64(c->sp + 0x28ull);
        c->x[28] = LD64(c->sp + 0x10ull);
        c->x[27] = LD64(c->sp + 0x18ull);
        c->x[29] = LD64(c->sp + 0x00ull);
        c->x[30] = LD64(c->sp + 0x08ull);
        c->sp += 0x60ull;
        return;
    }
    if (!fn && pc == 0x7106b1760cull) {
        c->x[8] = 0x3f44ull;
        ST32(c->x[26] + 8ull, 0x3f44u);
        pc = 0x7106b17628ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b17624ull) {
        ST32(c->x[26] + 8ull, (uint32_t)c->x[8]);
        pc = 0x7106b17628ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc >= 0x710149c344ull && pc <= 0x710149cc0cull) {
        static const struct { uint64_t pc; uint64_t off; uint64_t fn; uint64_t next; } fprop_cases[] = {
            {0x710149c344ull, 0x50ull,  0x710149d8d0ull, 0x710149cb0cull},
            {0x710149c37cull, 0x10ull,  0x710149cdd0ull, 0x710149cb0cull},
            {0x710149c3b4ull, 0x18ull,  0x710149cf30ull, 0x710149cb0cull},
            {0x710149c3ecull, 0x20ull,  0x710149d090ull, 0x710149cb0cull},
            {0x710149c424ull, 0x28ull,  0x710149d1f0ull, 0x710149cb0cull},
            {0x710149c45cull, 0x30ull,  0x710149d350ull, 0x710149cb0cull},
            {0x710149c494ull, 0x38ull,  0x710149d4b0ull, 0x710149cb0cull},
            {0x710149c4ccull, 0x40ull,  0x710149d610ull, 0x710149cb0cull},
            {0x710149c504ull, 0x08ull,  0x710149cc60ull, 0x710149cb0cull},
            {0x710149c53cull, 0x48ull,  0x710149d770ull, 0x710149cb0cull},
            {0x710149c574ull, 0x58ull,  0x710149da30ull, 0x710149cb0cull},
            {0x710149c5acull, 0x88ull,  0x710149e280ull, 0x710149cb0cull},
            {0x710149c5e4ull, 0x68ull,  0x710149dcf0ull, 0x710149cb0cull},
            {0x710149c61cull, 0x70ull,  0x710149de50ull, 0x710149cb0cull},
            {0x710149c654ull, 0x78ull,  0x710149dfb0ull, 0x710149cb0cull},
            {0x710149c73cull, 0x90ull,  0x710149e3f0ull, 0x710149cb0cull},
            {0x710149c774ull, 0x98ull,  0x710149e560ull, 0x710149cb0cull},
            {0x710149c7acull, 0xa0ull,  0x710149e6c0ull, 0x710149cb0cull},
            {0x710149c7e4ull, 0xa8ull,  0x710149e820ull, 0x710149cc40ull},
            {0x710149c870ull, 0xb8ull,  0x710149eae0ull, 0x710149cc40ull},
            {0x710149c8a8ull, 0xc0ull,  0x710149ec40ull, 0x710149cb0cull},
            {0x710149c8e0ull, 0xc8ull,  0x710149edb0ull, 0x710149cb0cull},
            {0x710149c918ull, 0xd0ull,  0x710149ef20ull, 0x710149cb0cull},
            {0x710149c950ull, 0xd8ull,  0x710149f080ull, 0x710149cb0cull},
            {0x710149c988ull, 0xe0ull,  0x710149f1e0ull, 0x710149cb0cull},
            {0x710149c9c0ull, 0xe8ull,  0x710149f340ull, 0x710149cc40ull},
            {0x710149c9f8ull, 0xf0ull,  0x710149f4b0ull, 0x710149cb0cull},
            {0x710149ca30ull, 0xf8ull,  0x710149f610ull, 0x710149cc40ull},
            {0x710149ca68ull, 0x100ull, 0x710149f770ull, 0x710149cb0cull},
        };
        for (size_t k = 0; k < sizeof(fprop_cases) / sizeof(fprop_cases[0]); k++) {
            if (fprop_cases[k].pc == pc) {
                uint64_t x8 = LD64(c->x[0]);
                c->x[8] = x8;
                ST64(c->x[29] - fprop_cases[k].off, x8);
                if ((x8 & 1ull) && (x8 & 0xfffffffffffffffeull)) {
                    c->x[0] = x8 & 0xfffffffffffffffeull;
                    if (LD8(0x7108c72630ull)) {
                        c->pc = 0x7101372500ull;
                        c->x[30] = pc + 0x28ull;
                        rt_dispatch(c);
                    }
                }
                c->x[0] = c->x[29] - fprop_cases[k].off;
                c->x[1] = c->x[21];
                c->pc = fprop_cases[k].fn;
                c->x[30] = pc + 0x34ull;
                rt_dispatch(c);
                pc = fprop_cases[k].next;
                fn = dispatch_lookup(pc);
                break;
            }
        }
        if (!fn && (pc == 0x710149c68cull || pc == 0x710149c6d0ull)) {
            uint64_t off = (pc == 0x710149c68cull) ? 0x80ull : 0x60ull;
            uint64_t call_fn = (pc == 0x710149c68cull) ? 0x710149e110ull : 0x710149db90ull;
            uint64_t x8 = LD64(c->x[0]);
            c->x[8] = x8;
            ST64(c->x[29] - off, x8);
            if ((x8 & 1ull) && (x8 & 0xfffffffffffffffeull)) {
                c->x[0] = x8 & 0xfffffffffffffffeull;
                if (LD8(0x7108c72630ull)) {
                    c->pc = 0x7101372500ull;
                    c->x[30] = pc + 0x28ull;
                    rt_dispatch(c);
                }
            }
            c->x[0] = c->x[29] - off;
            c->x[1] = c->x[21];
            c->pc = call_fn;
            c->x[30] = pc + 0x34ull;
            rt_dispatch(c);
            uint8_t flags = LD8(c->x[21] + 0x18ull);
            c->x[22] = c->x[0];
            if (!(flags & (1u << 6))) {
                pc = 0x710149cb10ull;
            } else {
                uint64_t v = LD64(c->x[22] + 0x38ull) | 0x0104000000000000ull;
                ST64(c->x[22] + 0x38ull, v);
                c->x[25] = 0;
                c->x[26] = 1;
                ST32(c->x[22] + 0x2cull, LD16(c->x[21] + 0x30ull));
                c->x[21] = LD64(c->x[21] + 8ull);
                pc = c->x[21] ? 0x710149cb28ull : 0x710149cbb8ull;
            }
            fn = dispatch_lookup(pc);
        }
        if (!fn && pc == 0x710149caa0ull) {
            uint64_t x8 = LD64(c->x[0]);
            c->x[8] = x8;
            ST64(c->sp + 0x138ull, x8);
            if ((x8 & 1ull) && (x8 & 0xfffffffffffffffeull)) {
                c->x[0] = x8 & 0xfffffffffffffffeull;
                if (LD8(0x7108c72630ull)) {
                    c->pc = 0x7101372500ull;
                    c->x[30] = 0x710149cac8ull;
                    rt_dispatch(c);
                }
            }
            c->x[0] = c->sp + 0x138ull;
            c->x[1] = c->x[21];
            c->pc = 0x710149f8d0ull;
            c->x[30] = 0x710149cad4ull;
            rt_dispatch(c);
            pc = 0x710149cb0cull;
            fn = dispatch_lookup(pc);
        }
        if (!fn && pc == 0x710149c81cull) {
            uint64_t x8 = LD64(c->x[0]);
            c->x[8] = x8;
            ST64(c->x[29] - 0xb0ull, x8);
            if ((x8 & 1ull) && (x8 & 0xfffffffffffffffeull)) {
                c->x[0] = x8 & 0xfffffffffffffffeull;
                if (LD8(0x7108c72630ull)) {
                    c->pc = 0x7101372500ull;
                    c->x[30] = 0x710149c844ull;
                    rt_dispatch(c);
                }
            }
            c->x[0] = c->x[29] - 0xb0ull;
            c->x[1] = c->x[21];
            c->pc = 0x710149e980ull;
            c->x[30] = 0x710149c850ull;
            rt_dispatch(c);
            c->x[22] = c->x[0];
            c->x[26] = 0;
            c->x[25] = 2;
            ST32(c->x[22] + 0x2cull, LD16(c->x[21] + 0x30ull));
            c->x[21] = LD64(c->x[21] + 8ull);
            pc = c->x[21] ? 0x710149cb28ull : 0x710149cbb8ull;
            fn = dispatch_lookup(pc);
        }
    }
    if (!fn && (pc == 0x710131603cull || pc == 0x7101316070ull || pc == 0x71013160a4ull)) {
        uint64_t sz = (pc == 0x7101316070ull) ? 8ull : (pc == 0x710131603cull ? 4ull : 2ull);
        uint64_t x8 = LD64(c->x[0]);
        uint64_t obj = LD64(x8 + 8ull);
        c->x[0] = obj;
        uint64_t range = LD64(obj + 8ull);
        uint64_t cur = LD64(range);
        uint64_t end = LD64(range + 8ull);
        if (cur + sz <= end) {
            if (sz == 8ull) ST64(c->x[1], LD64(cur));
            else if (sz == 4ull) ST32(c->x[1], LD32(cur));
            else ST16(c->x[1], LD16(cur));
            ST64(range, cur + sz);
            return;
        }
        if (LD8(obj + 0x2aull) & 1u) {
            pc = (sz == 8ull) ? 0x7101215d28ull : (sz == 4ull ? 0x7101215c98ull : 0x7101215c00ull);
            fn = dispatch_lookup(pc);
        } else {
            uint64_t vt = LD64(obj);
            c->x[2] = sz;
            c->x[3] = LD64(vt + 0x188ull);
            pc = c->x[3];
            fn = dispatch_lookup(pc);
        }
    }
    if (!fn && (pc == 0x710149acb4ull || pc == 0x710149acc0ull || pc == 0x710149acccull ||
                pc == 0x710149acd8ull || pc == 0x710149ace4ull)) {
        if (pc == 0x710149acb4ull) ST8(c->x[24], LD8(c->x[25]));
        else if (pc == 0x710149acc0ull) ST16(c->x[24], LD16(c->x[25]));
        else if (pc == 0x710149acccull) ST32(c->x[24], LD32(c->x[25]));
        else if (pc == 0x710149acd8ull) ST64(c->x[24], LD64(c->x[25]));
        else memcpy((void *)(uintptr_t)c->x[24], (const void *)(uintptr_t)c->x[25], 16);
        pc = 0x710149ab40ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x71012f38b8ull || pc == 0x71012f38c0ull)) {
        uint64_t shift = (pc == 0x71012f38b8ull) ? 2ull : 3ull;
        uint64_t sz = (uint64_t)(uint32_t)c->x[2] << shift;
        if (sz) memset((void *)(uintptr_t)c->x[24], 0, (size_t)sz);
        c->x[0] = c->x[24];
        c->x[1] = 0;
        c->x[2] = sz;
        uint32_t w8 = LD32(c->x[23] + 0x2cull);
        uint32_t w25 = (uint32_t)c->x[25] + 1u;
        c->x[25] = w25;
        c->x[8] = w8;
        pc = (w25 != w8) ? 0x71012f3738ull : 0x71012f3730ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc >= 0x7106dea8d0ull && pc <= 0x7106dea934ull) {
        static const struct { uint64_t pc; uint64_t fn; } audio_cases[] = {
            {0x7106dea8d0ull, 0x7106de6d6cull},
            {0x7106dea8e4ull, 0x7106de6e44ull},
            {0x7106dea8f8ull, 0x7106de6f0cull},
            {0x7106dea90cull, 0x7106de706cull},
            {0x7106dea920ull, 0x7106de71ccull},
            {0x7106dea934ull, 0x7106deafc8ull},
        };
        for (size_t k = 0; k < sizeof(audio_cases) / sizeof(audio_cases[0]); k++) {
            if (audio_cases[k].pc == pc) {
                c->v[0] = (uint64_t)LD32(c->x[19] + 0x184ull);
                c->x[0] = c->x[29] - 0xcull;
                c->x[1] = c->sp + 8ull;
                c->pc = audio_cases[k].fn;
                c->x[30] = pc + 0x14ull;
                rt_dispatch(c);
                c->x[1] = c->x[29] - 0xcull;
                c->x[2] = c->sp + 8ull;
                c->x[0] = c->x[19];
                c->pc = 0x7106de6ac8ull;
                c->x[30] = 0x7106dea954ull;
                rt_dispatch(c);
                c->x[19] = LD64(c->sp + 0x30ull);
                c->x[29] = LD64(c->sp + 0x20ull);
                c->x[30] = LD64(c->sp + 0x28ull);
                c->sp += 0x40ull;
                return;
            }
        }
    }
    if (!fn && (pc == 0x71012f3ca8ull || pc == 0x71012f3cb0ull || pc == 0x71012f3cc0ull || pc == 0x71012f3cc4ull)) {
        uint64_t shift = (pc == 0x71012f3cc4ull) ? 0ull : (pc == 0x71012f3ca8ull ? 1ull : (pc == 0x71012f3cb0ull ? 2ull : 3ull));
        uint64_t sz = (uint64_t)(uint32_t)c->x[2] << shift;
        if (sz) memset((void *)(uintptr_t)c->x[20], 0, (size_t)sz);
        c->x[0] = c->x[20];
        c->x[1] = 0;
        c->x[2] = sz;
        uint32_t w8 = LD32(c->x[23] + 0x2cull);
        uint32_t w21 = (uint32_t)c->x[21] + 1u;
        c->x[8] = w8;
        if (w21 != w8) {
            c->x[21] = w21;
        } else {
            c->x[23] = LD64(c->x[23] + 0x48ull);
            c->x[21] = 0;
        }
        pc = 0x71012f3c54ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710141e064ull || pc == 0x710141e074ull || pc == 0x710141e084ull)) {
        if (pc == 0x710141e064ull) ST32(c->x[1], LD32(c->x[28]));
        else if (pc == 0x710141e074ull) ST64(c->x[1], LD64(c->x[28]));
        else memcpy((void *)(uintptr_t)c->x[1], (const void *)(uintptr_t)c->x[28], 16);
        c->x[0] = LD16(c->x[24]);
        pc = 0x710141e098ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101308e0cull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x148ull);
        c->x[30] = 0x7101308e34ull;
        rt_dispatch(c);
        if (!(LD8(c->x[20] + 0x28ull) & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        int64_t x8 = (int64_t)(int32_t)LD32(c->x[19]);
        ST32(c->x[19], (uint32_t)((int32_t)x8 + 8));
        if (!(LD8(c->x[25]) & 4u)) {
            c->x[0] = LD64((uint64_t)((int64_t)LD64(c->x[24]) + x8));
            c->pc = 0x710130c8c0ull;
            c->x[30] = 0x7101308e6cull;
            rt_dispatch(c);
        }
        do {
            uint64_t vt2 = LD64(c->x[21]);
            c->x[0] = c->x[21];
            c->x[1] = c->x[19];
            c->x[2] = c->x[20];
            c->pc = LD64(vt2 + 0x318ull);
            c->x[30] = 0x7101308e88ull;
            rt_dispatch(c);
        } while ((c->x[0] & 0xffu) != 0x16u);
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710130920cull || pc == 0x7101309250ull || pc == 0x71013094a4ull ||
                pc == 0x71013094e8ull || pc == 0x7101309cd4ull)) {
        static const struct { uint64_t pc; uint64_t fast; uint64_t alt; uint64_t slow; } farc4_cases[] = {
            {0x710130920cull, 0x710130a208ull, 0x710130a94cull, 0x710130a958ull},
            {0x7101309250ull, 0x710130a218ull, 0x710130a984ull, 0x710130a990ull},
            {0x71013094a4ull, 0x710130a2d4ull, 0x710130ab48ull, 0x710130ab54ull},
            {0x71013094e8ull, 0x710130a2e4ull, 0x710130ab80ull, 0x710130ab8cull},
            {0x7101309cd4ull, 0x710130a5ecull, 0x710130affcull, 0x710130b008ull},
        };
        for (size_t k = 0; k < sizeof(farc4_cases) / sizeof(farc4_cases[0]); k++) {
            if (farc4_cases[k].pc == pc) {
                uint64_t x10 = LD64(c->x[25]);
                c->x[10] = x10;
                if (!(x10 & 1ull)) {
                    int64_t off = (int64_t)(int32_t)c->x[8];
                    ST32(c->sp, LD32((uint64_t)((int64_t)c->x[9] + off)));
                }
                uint64_t range = LD64(c->x[20] + 8ull);
                uint64_t cur = LD64(range);
                uint64_t end = LD64(range + 8ull);
                c->x[8] = range;
                c->x[9] = cur;
                c->x[12] = end;
                c->x[11] = cur + 4ull;
                if (cur + 4ull <= end) {
                    pc = farc4_cases[k].fast;
                } else if (x10 & (1ull << 16)) {
                    pc = farc4_cases[k].alt;
                } else {
                    uint64_t vt = LD64(c->x[20]);
                    c->x[1] = c->sp;
                    c->x[0] = c->x[20];
                    c->x[2] = 4ull;
                    c->pc = LD64(vt + 0x188ull);
                    c->x[30] = pc + 0x40ull;
                    rt_dispatch(c);
                    pc = farc4_cases[k].slow;
                }
                fn = dispatch_lookup(pc);
                break;
            }
        }
    }
    if (!fn && pc == 0x71013091ecull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309204ull;
        rt_dispatch(c);
        c->x[22] = 4ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309d18ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309d30ull;
        rt_dispatch(c);
        c->x[22] = 0x4eull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7101308d58ull || pc == 0x710130931cull)) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x150ull);
        c->x[30] = pc + 0x28ull;
        rt_dispatch(c);
        if (!(LD8(c->x[20] + 0x28ull) & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        ST32(c->x[19], LD32(c->x[19]) + 8u);
        pc = (pc == 0x710130931cull) ? 0x7101308ca8ull : 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013097ccull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x148ull);
        c->x[30] = 0x71013097f4ull;
        rt_dispatch(c);
        uint8_t w8 = LD8(c->x[20] + 0x28ull);
        c->x[8] = w8;
        if (!(w8 & 4u)) {
            pc = 0x710130a440ull;
        } else {
            uint32_t cur = LD32(c->x[19]);
            ST32(c->x[19], cur + 8u);
            uint64_t f25 = LD64(c->x[25]);
            c->x[8] = f25;
            pc = !(f25 & 1u) ? 0x710130a464ull : 0x7101309810ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7101308efcull || pc == 0x7101309594ull || pc == 0x7101309d88ull)) {
        int is_efc = (pc == 0x7101308efcull);
        int is_d88 = (pc == 0x7101309d88ull);
        uint64_t reg_ptr = c->sp + 8ull;
        if (is_efc) c->x[23] = reg_ptr;
        else if (is_d88) c->x[22] = reg_ptr;
        else c->x[21] = reg_ptr;
        ST32(c->sp + 8ull, 0u);
        ST64(c->x[29] - 0x10ull, 0ull);
        ST64(c->sp, 0ull);
        c->v[0] = 0;
        uint8_t w10 = LD8(c->x[25]);
        c->x[10] = w10;
        if (w10 & 1u) {
            pc = is_efc ? 0x710130a0f4ull : (is_d88 ? 0x710130b04cull : 0x710130abd0ull);
        } else {
            uint64_t x1 = (uint64_t)((int64_t)c->x[9] + (int64_t)(int32_t)c->x[8]);
            uint64_t x0 = c->sp;
            c->x[1] = x1;
            c->x[0] = x0;
            if ((x1 | x0) & 8ull) {
                pc = is_efc ? 0x710130a0dcull : (is_d88 ? 0x710130b034ull : 0x710130abb8ull);
            } else {
                ST64(c->sp, LD64(x1));
                c->x[1] = x1 + 8ull;
                c->x[2] = 4ull;
                c->x[0] = reg_ptr;
                pc = is_efc ? 0x710130a0e0ull : (is_d88 ? 0x710130b038ull : 0x710130abbcull);
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101308ce0ull) {
        for (;;) {
            uint8_t w10 = LD8(c->x[25]);
            c->x[10] = w10;
            if (!(w10 & 1u)) {
                int64_t off = (int64_t)(int32_t)c->x[8];
                ST8(c->sp, LD8((uint64_t)((int64_t)c->x[9] + off)));
            }
            uint64_t range = LD64(c->x[20] + 8ull);
            uint64_t cur = LD64(range);
            uint64_t end = LD64(range + 8ull);
            if (cur + 1ull <= end) {
                ST8(c->sp, LD8(cur));
                ST64(range, cur + 1ull);
            } else {
                uint64_t vt = LD64(c->x[20]);
                c->x[1] = c->sp;
                c->x[0] = c->x[20];
                c->x[2] = 1ull;
                c->pc = LD64(vt + 0x188ull);
                c->x[30] = 0x7101308d1cull;
                rt_dispatch(c);
            }
            uint8_t w8 = LD8(c->x[25]);
            c->x[8] = w8;
            if (!(w8 & 4u)) {
                int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
                uint64_t x9 = LD64(c->x[24]);
                ST8((uint64_t)((int64_t)x9 + off), LD8(c->sp));
            }
            int64_t x10 = (int64_t)(int32_t)LD32(c->x[19]);
            c->x[22] = 0x1full;
            int32_t next_off = (int32_t)x10 + 1;
            ST32(c->x[19], (uint32_t)next_off);
            uint64_t x9 = LD64(c->x[24]);
            uint8_t b = LD8((uint64_t)((int64_t)x9 + x10));
            c->x[9] = x9;
            c->x[10] = b;
            c->x[8] = (uint64_t)(int64_t)next_off;
            if (b == 0) {
                pc = 0x710130a078ull;
                break;
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7101308f40ull || pc == 0x71013096bcull || pc == 0x7101309a48ull)) {
        int is_6bc = (pc == 0x71013096bcull);
        int is_a48 = (pc == 0x7101309a48ull);
        uint8_t w10 = LD8(c->x[25]);
        c->x[10] = w10;
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST8(c->sp, LD8((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t range = LD64(c->x[20] + 8ull);
        uint64_t cur = LD64(range);
        uint64_t end = LD64(range + 8ull);
        c->x[8] = range;
        c->x[9] = cur;
        c->x[11] = end;
        c->x[10] = cur + 1ull;
        if (cur + 1ull <= end) {
            pc = is_a48 ? 0x710130a4c4ull : (is_6bc ? 0x710130a384ull : 0x71013091b8ull);
        } else {
            uint64_t vt = LD64(c->x[20]);
            c->x[1] = c->sp;
            c->x[0] = c->x[20];
            c->x[2] = 1ull;
            c->pc = LD64(vt + 0x188ull);
            c->x[30] = pc + 0x3cull;
            rt_dispatch(c);
            pc = is_a48 ? 0x710130a4d0ull : (is_6bc ? 0x710130a390ull : 0x71013091c4ull);
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309040ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101309058ull;
        rt_dispatch(c);
        c->x[22] = 0x4full;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7101308f90ull || pc == 0x7101309e58ull)) {
        int is_e58 = (pc == 0x7101309e58ull);
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x150ull);
        c->x[30] = pc + 0x28ull;
        rt_dispatch(c);
        if (!(LD8(c->x[20] + 0x28ull) & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        ST32(c->x[19], LD32(c->x[19]) + 8u);
        uint64_t vt2 = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt2 + 0x318ull);
        c->x[30] = pc + 0x64ull;
        rt_dispatch(c);
        c->x[22] = is_e58 ? 0x64ull : 0x42ull;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309978ull) {
        uint8_t w10 = LD8(c->x[25]);
        c->x[10] = w10;
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = 0x7101123d30ull;
        c->x[30] = 0x7101309994ull;
        rt_dispatch(c);
        if (!(LD8(c->x[20] + 0x28ull) & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        c->x[22] = 0x35ull;
        ST32(c->x[19], LD32(c->x[19]) + 8u);
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309a04ull) {
        uint64_t x10 = LD64(c->x[25]);
        c->x[10] = x10;
        if (!(x10 & 1ull)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t range = LD64(c->x[20] + 8ull);
        uint64_t cur = LD64(range);
        uint64_t end = LD64(range + 8ull);
        c->x[8] = range;
        c->x[9] = cur;
        c->x[11] = end;
        c->x[12] = cur + 8ull;
        if (cur + 8ull <= end) {
            pc = 0x710130a4acull;
        } else if (x10 & (1ull << 16)) {
            pc = 0x710130ad90ull;
        } else {
            uint64_t vt = LD64(c->x[20]);
            c->x[1] = c->sp;
            c->x[0] = c->x[20];
            c->x[2] = 8ull;
            c->pc = LD64(vt + 0x188ull);
            c->x[30] = 0x7101309a44ull;
            rt_dispatch(c);
            pc = 0x710130ad9cull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309844ull) {
        c->x[0] = c->x[21];
        c->pc = 0x71014bb47cull;
        c->x[30] = 0x710130984cull;
        rt_dispatch(c);
        if (c->x[0] == 0 || !(LD8(c->x[20] + 0x28ull) & 1u) || (int32_t)LD32(c->x[20] + 0x40ull) >= 0x12f) {
            pc = 0x710130a098ull;
        } else {
            uint64_t vt = LD64(c->x[20]);
            c->x[1] = c->sp;
            c->x[0] = c->x[20];
            ST64(c->sp, 0ull);
            c->pc = LD64(vt + 0x150ull);
            c->x[30] = 0x710130987cull;
            rt_dispatch(c);
            if (!(LD8(c->x[20] + 0x28ull) & 4u)) {
                int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
                ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
            }
            ST32(c->x[19], LD32(c->x[19]) + 8u);
            pc = 0x710130a0b0ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101308da8ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = 0x7101308dc0ull;
        rt_dispatch(c);
        uint64_t w8 = LD64(c->x[20] + 0x28ull);
        c->x[8] = w8;
        if (!(w8 & 1ull)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST32(c->sp, LD32((uint64_t)((int64_t)LD64(c->x[24]) + off)));
        }
        uint64_t range = LD64(c->x[20] + 8ull);
        uint64_t cur = LD64(range);
        uint64_t end = LD64(range + 8ull);
        c->x[9] = range;
        c->x[10] = cur;
        c->x[12] = end;
        c->x[11] = cur + 4ull;
        if (cur + 4ull <= end) {
            pc = 0x7101308f80ull;
        } else if (w8 & (1ull << 16)) {
            pc = 0x7101309fe0ull;
        } else {
            uint64_t vt2 = LD64(c->x[20]);
            c->x[1] = c->sp;
            c->x[0] = c->x[20];
            c->x[2] = 4ull;
            c->pc = LD64(vt2 + 0x188ull);
            c->x[30] = 0x7101308e08ull;
            rt_dispatch(c);
            pc = 0x7101309fecull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710130952cull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x160ull);
        c->x[30] = 0x7101309554ull;
        rt_dispatch(c);
        if (!(LD8(c->x[20] + 0x28ull) & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        int64_t x8 = (int64_t)(int32_t)LD32(c->x[19]);
        ST32(c->x[19], (uint32_t)((int32_t)x8 + 8));
        if (LD8(c->x[25]) & 4u) {
            pc = 0x710130a2f4ull;
        } else {
            c->x[0] = LD64((uint64_t)((int64_t)LD64(c->x[24]) + x8));
            c->pc = 0x710130c8c0ull;
            c->x[30] = 0x710130958cull;
            rt_dispatch(c);
            c->x[22] = 0x20ull;
            pc = 0x710130a078ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x71013098a4ull || pc == 0x71013098b0ull || pc == 0x71013098ccull)) {
        if (pc == 0x71013098a4ull) c->x[22] = 0x34ull;
        int at_b0 = (pc == 0x71013098b0ull);
        for (;;) {
            if (at_b0) {
                int32_t x10 = (int32_t)LD32(c->x[19]);
                int32_t x8 = x10 + 2;
                int32_t x11 = x10 + 1;
                ST32(c->x[19], (uint32_t)x8);
                uint64_t x9 = LD64(c->x[24]);
                uint8_t hi = LD8((uint64_t)((int64_t)x9 + (int64_t)x11));
                c->x[9] = x9;
                c->x[8] = (uint64_t)(int64_t)x8;
                if (hi == 0 && LD8((uint64_t)((int64_t)x9 + (int64_t)x10)) == 0) {
                    pc = 0x710130a078ull;
                    break;
                }
            }
            at_b0 = 1;
            uint64_t x10 = LD64(c->x[25]);
            c->x[10] = x10;
            if (!(x10 & 1ull)) {
                int64_t off = (int64_t)(int32_t)c->x[8];
                ST16(c->sp, LD16((uint64_t)((int64_t)c->x[9] + off)));
            }
            uint64_t range = LD64(c->x[20] + 8ull);
            uint64_t cur = LD64(range);
            uint64_t end = LD64(range + 8ull);
            if (cur + 2ull <= end) {
                ST16(c->sp, LD16(cur));
                ST64(range, cur + 2ull);
            } else if (x10 & (1ull << 16)) {
                c->x[1] = c->sp;
                c->x[0] = c->x[20];
                c->pc = 0x7101215c00ull;
                c->x[30] = 0x710130995cull;
                rt_dispatch(c);
            } else {
                uint64_t vt = LD64(c->x[20]);
                c->x[1] = c->sp;
                c->x[0] = c->x[20];
                c->x[2] = 2ull;
                c->pc = LD64(vt + 0x188ull);
                c->x[30] = 0x710130990cull;
                rt_dispatch(c);
            }
            uint8_t w8 = LD8(c->x[25]);
            c->x[8] = w8;
            if (!(w8 & 4u)) {
                int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
                ST16((uint64_t)((int64_t)LD64(c->x[24]) + off), LD16(c->sp));
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710130911cull) {
        uint64_t x10 = LD64(c->x[25]);
        c->x[10] = x10;
        if (!(x10 & 1ull)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST16(c->sp, LD16((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t range = LD64(c->x[20] + 8ull);
        uint64_t cur = LD64(range);
        uint64_t end = LD64(range + 8ull);
        c->x[8] = range;
        c->x[9] = cur;
        c->x[12] = end;
        c->x[11] = cur + 2ull;
        if (cur + 2ull <= end) {
            pc = 0x710130a1acull;
        } else if (x10 & (1ull << 16)) {
            pc = 0x710130a74cull;
        } else {
            uint64_t vt = LD64(c->x[20]);
            c->x[1] = c->sp;
            c->x[0] = c->x[20];
            c->x[2] = 2ull;
            c->pc = LD64(vt + 0x188ull);
            c->x[30] = 0x710130915cull;
            rt_dispatch(c);
            pc = 0x710130a758ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7103db1a24ull) {
        c->x[0] = c->x[22];
        c->x[1] = c->x[23];
        c->pc = 0x7103dd9980ull;
        c->x[30] = 0x7103db1a30ull;
        rt_dispatch(c);
        int32_t idx = (int32_t)c->x[0];
        if (idx == -1) {
            pc = 0x7103db1becull;
        } else {
            uint64_t x8 = LD64(c->x[22] + 0x148ull);
            uint64_t entry = (uint64_t)((int64_t)x8 + (int64_t)idx * 0x18);
            uint64_t val = LD64(entry + 0x10ull);
            c->x[8] = val;
            if (val == 0) {
                pc = 0x7103db1becull;
            } else {
                ST64(c->x[19], val);
                c->x[8] = 3ull;
                pc = 0x7103db1b20ull;
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7104110db4ull) {
        int32_t w28 = (int32_t)c->x[28], w20 = (int32_t)c->x[20];
        if (w28 >= w20) {
            pc = 0x7104110f54ull;
        } else {
            c->x[9] = LD64(c->x[8] + ((uint64_t)(uint32_t)w28 << 3));
            int32_t sp50 = (int32_t)LD32(c->sp + 0x50ull);
            int32_t w27 = (int32_t)c->x[27];
            if (w27 < w20) {
                pc = 0x7104110f64ull;
            } else {
                c->x[10] = 0;
                if (sp50 < w20) {
                    c->x[11] = (uint64_t)(int64_t)sp50;
                    pc = 0x7104110f70ull;
                } else {
                    c->x[11] = 0;
                    pc = 0x7104110f74ull;
                }
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7103db19d8ull) {
        c->x[0] = c->x[22];
        c->x[1] = c->x[23];
        c->x[2] = c->x[19];
        c->pc = 0x7103db1cb0ull;
        c->x[30] = 0x7103db19e8ull;
        rt_dispatch(c);
        if (!(c->x[0] & 1u)) {
            pc = 0x7103db1becull;
        } else {
            c->x[0] = 1ull;
            pc = 0x7103db1c8cull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710244e9f8ull || pc == 0x710244ea34ull || pc == 0x710244ea40ull)) {
        if (pc == 0x710244e9f8ull) ST8(c->x[20], LD8(c->x[21]));
        else if (pc == 0x710244ea34ull) ST16(c->x[20], LD16(c->x[21]));
        else memcpy((void *)(uintptr_t)c->x[20], (const void *)(uintptr_t)c->x[21], 16);
        pc = 0x710244eb84ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710697e760ull) {
        int32_t w11 = (int32_t)c->x[11], w15 = (int32_t)c->x[15];
        if (w11 < w15) {
            pc = 0x710697e6fcull;
        } else if (w15 >= w11) {
            if (w11 == 0x110000) {
                pc = 0x710697e8ecull;
            } else {
                int32_t w12 = (int32_t)c->x[12], w13 = (int32_t)c->x[13];
                c->x[11] = LD32((uint64_t)((int64_t)c->x[8] + ((int64_t)w12 << 2)));
                c->x[12] = (uint32_t)(w12 + 1);
                c->x[15] = LD32((uint64_t)((int64_t)c->x[20] + ((int64_t)w13 << 2)));
                c->x[13] = (uint32_t)(w13 + 1);
                c->x[21] = 2ull;
                pc = 0x710697e710ull;
            }
        } else {
            int32_t w13 = (int32_t)c->x[13];
            c->x[15] = LD32((uint64_t)((int64_t)c->x[20] + ((int64_t)w13 << 2)));
            c->x[13] = (uint32_t)(w13 + 1);
            c->x[21] = 3ull;
            pc = 0x710697e710ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710697e780ull) {
        int32_t w11 = (int32_t)c->x[11], w15 = (int32_t)c->x[15];
        if (w15 >= w11) {
            if (w11 >= w15) {
                pc = 0x710697e870ull;
            } else {
                int32_t w12 = (int32_t)c->x[12];
                c->x[11] = LD32((uint64_t)((int64_t)c->x[8] + ((int64_t)w12 << 2)));
                c->x[12] = (uint32_t)(w12 + 1);
                c->x[21] = 3ull;
                pc = 0x710697e710ull;
            }
        } else {
            int32_t w14 = (int32_t)c->x[14], w13 = (int32_t)c->x[13];
            c->x[21] = 0;
            ST32((uint64_t)((int64_t)c->x[9] + ((int64_t)w14 << 2)), (uint32_t)w15);
            c->x[14] = (uint32_t)(w14 + 1);
            c->x[15] = LD32((uint64_t)((int64_t)c->x[20] + ((int64_t)w13 << 2)));
            c->x[13] = (uint32_t)(w13 + 1);
            pc = 0x710697e710ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710697e7a0ull) {
        int32_t w11 = (int32_t)c->x[11], w15 = (int32_t)c->x[15];
        if (w15 <= w11) {
            if (w11 == 0x110000) {
                pc = 0x710697e8ecull;
            } else {
                int32_t w14 = (int32_t)c->x[14], w12 = (int32_t)c->x[12], w13 = (int32_t)c->x[13];
                ST32((uint64_t)((int64_t)c->x[9] + ((int64_t)w14 << 2)), (uint32_t)w11);
                c->x[21] = 0;
                c->x[11] = LD32((uint64_t)((int64_t)c->x[8] + ((int64_t)w12 << 2)));
                c->x[14] = (uint32_t)(w14 + 1);
                c->x[12] = (uint32_t)(w12 + 1);
                c->x[15] = LD32((uint64_t)((int64_t)c->x[20] + ((int64_t)w13 << 2)));
                c->x[13] = (uint32_t)(w13 + 1);
                pc = 0x710697e710ull;
            }
        } else if (w15 == 0x110000) {
            c->x[11] = (uint32_t)w15;
            pc = 0x710697e8ecull;
        } else {
            int32_t w14 = (int32_t)c->x[14], w12 = (int32_t)c->x[12], w13 = (int32_t)c->x[13];
            ST32((uint64_t)((int64_t)c->x[9] + ((int64_t)w14 << 2)), (uint32_t)w15);
            c->x[21] = 0;
            c->x[11] = LD32((uint64_t)((int64_t)c->x[8] + ((int64_t)w12 << 2)));
            c->x[14] = (uint32_t)(w14 + 1);
            c->x[12] = (uint32_t)(w12 + 1);
            c->x[15] = LD32((uint64_t)((int64_t)c->x[20] + ((int64_t)w13 << 2)));
            c->x[13] = (uint32_t)(w13 + 1);
            pc = 0x710697e710ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710244ebc0ull || pc == 0x710244ebccull || pc == 0x710244ebd8ull || pc == 0x710244ebe4ull)) {
        if (pc == 0x710244ebc0ull) {
            memcpy((void *)(uintptr_t)c->x[24], (const void *)(uintptr_t)c->x[21], 16);
            pc = 0x710244eb84ull;
        } else {
            if (pc == 0x710244ebccull) ST32(c->x[20], LD32(c->x[24]));
            else if (pc == 0x710244ebd8ull) ST64(c->x[20], LD64(c->x[24]));
            else memcpy((void *)(uintptr_t)c->x[20], (const void *)(uintptr_t)c->x[24], 16);
            pc = 0x710244eaf8ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710139325cull) {
        uint64_t x8 = LD64(c->sp + 0x38ull);
        uint64_t x26 = LD64(c->sp + 0x40ull) + x8;
        uint64_t end = LD64(c->sp + 0x30ull);
        c->x[26] = x26;
        c->x[8] = end;
        if (x26 == end) {
            pc = 0x71013931f0ull;
        } else {
            c->x[20] = LD64(c->sp + 0x28ull);
            ST64(c->sp + 0x40ull, x26);
            pc = 0x7101393284ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710141e8f4ull || pc == 0x710141e954ull || pc == 0x710141e960ull || pc == 0x710141e96cull)) {
        if (pc == 0x710141e8f4ull) {
            uint64_t v = LD16(c->x[2]); c->x[8] = v; ST16(c->x[23], (uint32_t)v);
        } else if (pc == 0x710141e954ull) {
            uint64_t v = LD32(c->x[2]); c->x[8] = v; ST32(c->x[23], (uint32_t)v);
        } else if (pc == 0x710141e960ull) {
            uint64_t v = LD64(c->x[2]); c->x[8] = v; ST64(c->x[23], v);
        } else {
            c->v[0] = LD128(c->x[2]); ST128(c->x[23], c->v[0]);
        }
        pc = 0x710141e584ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7101309d48ull || pc == 0x7101309d68ull)) {
        uint64_t ret_lr = (pc == 0x7101309d48ull) ? 0x7101309d60ull : 0x7101309d80ull;
        uint32_t next_x22 = (pc == 0x7101309d48ull) ? 0x51u : 0x5du;
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull);
        c->x[30] = ret_lr;
        rt_dispatch(c);
        c->x[22] = next_x22;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71042cf104ull) {
        ST64(c->x[23] + 0xd8ull, 0ull);
        c->x[2] = c->x[23];
        uint32_t cnt = LD32(c->x[19] + 0x490ull) + 1u;
        ST32(c->x[19] + 0x490ull, cnt);
        c->x[2] += 164ull;
        uint32_t cap = LD32(c->x[2]);
        c->x[0] = LD32(c->x[2] - 4ull);
        if ((uint32_t)c->x[0] == cap) {
            c->x[1] = c->x[2] - 0xcull;
            c->x[0] = 0x404u;
            c->pc = 0x71010262a0ull;
            c->x[30] = 0x71042cf134ull;
            rt_dispatch(c);
        }
        ST32(c->x[23] + 0xa0ull, (uint32_t)c->x[0] + 1u);
        uint64_t arr = LD64(c->x[23] + 0x98ull);
        uint32_t val = LD32(c->x[19] + 0x490ull);
        ST32(arr + ((uint64_t)(int64_t)(int32_t)c->x[0] << 2), val);
        pc = 0x71042cf2b8ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710244ea8cull || pc == 0x710244ea98ull || pc == 0x710244eba8ull || pc == 0x710244ebb4ull)) {
        uint64_t dst = (pc <= 0x710244ea98ull) ? c->x[20] : c->x[24];
        if (pc == 0x710244ea8cull || pc == 0x710244eba8ull) {
            uint64_t v = LD32(c->x[21]); c->x[8] = v; ST32(dst, (uint32_t)v);
        } else {
            uint64_t v = LD64(c->x[21]); c->x[8] = v; ST64(dst, v);
        }
        pc = 0x710244eb84ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101e53540ull) {
        uint64_t x21 = LD64(c->x[19] + 0x40ull);
        c->x[21] = x21;
        uint32_t x9 = LD8(x21 + 0x78ull);
        uint32_t x8 = LD32(x21 + 0x7cull);
        c->x[9] = x9;
        c->x[8] = x8;
        c->x[10] = x8 & 4u;
        if (x21 != 0 && x9 >= 2u && (x8 & 4u) != 0) {
            double scale;
            memcpy(&scale, (const void *)(uintptr_t)(c->x[22] + 8ull), 8);
            float *fv = (float *)(uintptr_t)(x21 + 0x130ull);
            for (int i = 0; i < 6; i++) fv[i] = (float)((double)fv[i] * scale);
        }
        if ((x8 >> 4) & 1) {
            c->x[0] = x21;
            c->pc = 0x7101c7d69cull; c->x[30] = 0x7101e535a4ull; rt_dispatch(c);
        }
        c->x[0] = x21;
        c->pc = 0x7101c7ced8ull; c->x[30] = 0x7101e535acull; rt_dispatch(c);
        c->x[1] = LD64(c->x[22] + 16ull);
        c->x[5] = LD64(c->x[22] + 24ull);
        uint64_t tmp = c->x[23] + (c->x[20] << 5);
        c->x[8] = tmp;
        c->x[0] = x21;
        c->x[2] = (uint32_t)c->x[20];
        c->x[3] = tmp + 8ull;
        c->x[4] = tmp + 16ull;
        c->pc = 0x7101c7d580ull; c->x[30] = 0x7101e535c8ull; rt_dispatch(c);
        c->x[0] = c->x[19];
        c->pc = 0x7101e628fcull; c->x[30] = 0x7101e535d0ull; rt_dispatch(c);
        ST32(c->x[19] + 0x18ull, 0xffffffffu);
        pc = 0x7101e53604ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710130974cull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x148ull);
        c->x[30] = 0x7101309774ull;
        rt_dispatch(c);
        uint8_t w8 = LD8(c->x[20] + 0x28ull);
        if (!(w8 & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        int64_t off8 = (int64_t)(int32_t)LD32(c->x[19]);
        ST32(c->x[19], (uint32_t)off8 + 8u);
        uint8_t w9 = LD8(c->x[25]);
        if (!(w9 & 4u)) {
            c->x[0] = LD64((uint64_t)((int64_t)LD64(c->x[24]) + off8));
            c->pc = 0x710130c8c0ull;
            c->x[30] = 0x71013097acull;
            rt_dispatch(c);
        }
        uint64_t vt21 = LD64(c->x[21]);
        c->x[0] = c->x[21];
        c->x[1] = c->x[19];
        c->x[2] = c->x[20];
        c->pc = LD64(vt21 + 0x318ull);
        c->x[30] = 0x71013097c4ull;
        rt_dispatch(c);
        c->x[22] = 0x2eu;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101c3d5b0ull) {
        uint64_t p3c8 = LD64(c->x[19] + 0x3c8ull);
        ST64(p3c8 + (c->x[22] << 3), 0ull);
        uint64_t p380 = LD64(c->x[19] + 0x380ull) + (uint64_t)((int64_t)(int32_t)c->x[22] * 12ll);
        ST64(p380, 0ull);
        ST32(p380 + 8ull, 0u);
        uint32_t w21 = (uint32_t)c->x[21];
        if (w21 != 4u && w21 != 1u) {
            pc = 0x7101c3d744ull;
        } else {
            uint64_t d_bits = LD64(LD64(c->x[19] + 0x3b0ull) + (c->x[22] << 3));
            double d, eps_d = 1e-8;
            memcpy(&d, &d_bits, 8);
            uint64_t eps_bits = 0x3e45798ee2308c3aull;
            memcpy(&eps_d, &eps_bits, 8);
            double inv_d = ((d < 0 ? -d : d) > eps_d) ? (1.0 / d) : 0.0;
            uint64_t inv_bits;
            memcpy(&inv_bits, &inv_d, 8);
            ST64(p3c8 + (c->x[22] << 3), inv_bits);
            uint64_t q = LD64(c->x[19] + 0x368ull) + (uint64_t)((int64_t)(int32_t)c->x[22] * 12ll);
            float fv[3], eps_f;
            uint32_t eps_f_bits = 0x38d1b717u;
            memcpy(&eps_f, &eps_f_bits, 4);
            memcpy(fv, (const void *)(uintptr_t)q, 12);
            int small_f = ((fv[0] < 0 ? -fv[0] : fv[0]) <= eps_f &&
                           (fv[1] < 0 ? -fv[1] : fv[1]) <= eps_f &&
                           (fv[2] < 0 ? -fv[2] : fv[2]) <= eps_f);
            if (small_f || (d < 0 ? -d : d) <= eps_d) {
                pc = 0x7101c3d6e4ull;
            } else {
                float r0 = 1.0f / fv[0], r1 = 1.0f / fv[1], r2 = 1.0f / fv[2];
                uint32_t u0, u1, u2;
                memcpy(&u0, &r0, 4); memcpy(&u1, &r1, 4); memcpy(&u2, &r2, 4);
                c->v[0] = ((__uint128_t)u1 << 32) | u0;
                c->v[1] = u2;
                pc = 0x7101c3d6f4ull;
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309060ull) {
        uint64_t x10 = LD64(c->x[25]);
        if (!(x10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST32(c->sp, LD32((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t x8 = LD64(c->x[20] + 8ull);
        uint64_t x9 = LD64(x8);
        uint64_t x12 = LD64(x8 + 8ull);
        c->x[8] = x8; c->x[9] = x9; c->x[12] = x12;
        c->x[11] = x9 + 4ull; c->x[10] = x10;
        if (x9 + 4ull <= x12) {
            pc = 0x710130a148ull;
        } else if ((x10 >> 16) & 1u) {
            pc = 0x710130a6b8ull;
        } else {
            uint64_t vt = LD64(c->x[20]);
            c->x[1] = c->sp;
            c->x[0] = c->x[20];
            c->x[2] = 4u;
            c->pc = LD64(vt + 0x188ull);
            c->x[30] = 0x71013090a0ull;
            rt_dispatch(c);
            pc = 0x710130a6c4ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101479214ull) {
        c->x[9] = c->x[8] + 2ull;
        ST64(c->x[29] - 16ull, 0ull); ST64(c->x[29] - 8ull, 0ull);
        c->x[21] = 0x7108c8c3e0ull;
        c->x[0] = LD64(c->x[20] + 0x18ull);
        ST64(c->x[20] + 0x20ull, c->x[9]);
        uint8_t op1 = LD8(c->x[8] + 1ull);
        c->x[2] = c->x[29] - 0x10ull; c->x[1] = c->x[20];
        c->pc = LD64(0x7108c8c3e0ull + ((uint64_t)op1 << 3)); c->x[30] = 0x7101479240ull; rt_dispatch(c);

        c->x[0] = LD64(c->x[20] + 24ull); uint64_t x8_2 = LD64(c->x[20] + 32ull);
        c->x[2] = c->x[29] - 0x20ull;
        ST64(c->x[29] - 32ull, 0ull); ST64(c->x[29] - 24ull, 0ull);
        c->x[1] = c->x[20]; ST64(c->x[20] + 0x20ull, x8_2 + 1ull);
        uint8_t op2 = LD8(x8_2);
        c->pc = LD64(0x7108c8c3e0ull + ((uint64_t)op2 << 3)); c->x[30] = 0x7101479264ull; rt_dispatch(c);

        c->x[0] = LD64(c->x[20] + 24ull); uint64_t x8_3 = LD64(c->x[20] + 32ull);
        c->x[2] = c->sp + 0x20ull;
        ST64(c->sp + 32ull, 0ull); ST64(c->sp + 40ull, 0ull);
        c->x[1] = c->x[20]; ST64(c->x[20] + 0x20ull, x8_3 + 1ull);
        uint8_t op3 = LD8(x8_3);
        c->pc = LD64(0x7108c8c3e0ull + ((uint64_t)op3 << 3)); c->x[30] = 0x7101479288ull; rt_dispatch(c);

        c->x[0] = c->x[29] + 0x1cull; c->x[1] = c->sp + 0x20ull;
        c->pc = 0x7101119eecull; c->x[30] = 0x7101479294ull; rt_dispatch(c);
        c->x[0] = c->x[29] + 0x18ull; c->x[1] = c->x[29] - 0x20ull;
        c->pc = 0x7101119eecull; c->x[30] = 0x71014792a0ull; rt_dispatch(c);
        c->x[8] = c->sp + 0x10ull; c->x[0] = c->x[29] + 0x1cull; c->x[1] = c->x[29] + 0x18ull; c->x[2] = c->x[29] - 0x10ull;
        c->pc = 0x71011034c4ull; c->x[30] = 0x71014792b4ull; rt_dispatch(c);
        c->x[1] = c->sp + 0x10ull; c->x[0] = c->x[19];
        c->pc = 0x71010f77dcull; c->x[30] = 0x71014792c0ull; rt_dispatch(c);

        c->x[0] = LD64(c->sp + 0x10ull);
        if (c->x[0] != 0) {
            c->pc = LD64(LD64(c->x[0]) + 0x18ull); c->x[30] = 0x71014792d4ull; rt_dispatch(c);
        }
        c->x[0] = LD64(c->sp + 0x20ull);
        if (c->x[0] != 0) {
            c->pc = 0x71010b70f8ull; c->x[30] = 0x71014792e0ull; rt_dispatch(c);
        }
        c->x[0] = LD64(c->x[29] - 32ull);
        if (c->x[0] != 0) {
            c->pc = 0x71010b70f8ull; c->x[30] = 0x7101479450ull; rt_dispatch(c);
        }
        c->x[0] = LD64(c->x[29] - 16ull);
        if (c->x[0] != 0) {
            c->pc = 0x71010b70f8ull; c->x[30] = 0x710147945cull; rt_dispatch(c);
        }
        pc = 0x7101479200ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x71014792e4ull || pc == 0x7101479334ull)) {
        uint64_t is_334 = (pc == 0x7101479334ull);
        ST64(c->x[29] - 16ull, 0ull); ST64(c->x[29] - 8ull, 0ull);
        c->x[0] = LD64(c->x[20] + 0x18ull);
        c->x[2] = c->x[29] - 0x10ull;
        c->x[1] = c->x[20];
        ST64(c->x[20] + 0x20ull, c->x[8] + 2ull);
        uint8_t op = LD8(c->x[8] + 1ull);
        c->pc = LD64(0x7108c8c3e0ull + ((uint64_t)op << 3)); c->x[30] = pc + 0x28ull; rt_dispatch(c);
        c->x[8] = c->x[29] - 0x20ull;
        c->x[0] = c->x[29] - 0x10ull;
        c->pc = is_334 ? 0x71010fe0e0ull : 0x71010fdf80ull; c->x[30] = pc + 0x34ull; rt_dispatch(c);
        c->x[1] = c->x[29] - 0x20ull; c->x[0] = c->x[19];
        c->pc = 0x71010f77dcull; c->x[30] = pc + 0x40ull; rt_dispatch(c);
        c->x[0] = LD64(c->x[29] - 0x20ull);
        if (c->x[0] != 0) {
            c->pc = LD64(LD64(c->x[0]) + 0x18ull); c->x[30] = 0x710147938cull; rt_dispatch(c);
        }
        c->x[0] = LD64(c->x[29] - 0x10ull);
        if (c->x[0] != 0) {
            c->pc = 0x71010b70f8ull; c->x[30] = 0x710147945cull; rt_dispatch(c);
        }
        pc = 0x7101479200ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101479390ull) {
        c->x[9] = c->x[8] + 0xaull;
        ST64(c->x[29] - 16ull, 0ull); ST64(c->x[29] - 8ull, 0ull);
        c->x[21] = 0x7108c8c3e0ull;
        c->x[0] = LD64(c->x[20] + 0x18ull);
        ST64(c->x[20] + 0x20ull, c->x[9]);
        uint8_t op1 = LD8(c->x[8] + 9ull);
        c->x[2] = c->x[29] - 0x10ull; c->x[1] = c->x[20];
        c->pc = LD64(0x7108c8c3e0ull + ((uint64_t)op1 << 3)); c->x[30] = 0x71014793bcull; rt_dispatch(c);

        c->x[0] = LD64(c->x[20] + 0x18ull); uint64_t x8_2 = LD64(c->x[20] + 0x20ull);
        c->x[2] = c->x[29] - 0x20ull;
        ST64(c->x[29] - 32ull, 0ull); ST64(c->x[29] - 24ull, 0ull);
        c->x[1] = c->x[20]; ST64(c->x[20] + 0x20ull, x8_2 + 1ull);
        uint8_t op2 = LD8(x8_2);
        c->pc = LD64(0x7108c8c3e0ull + ((uint64_t)op2 << 3)); c->x[30] = 0x71014793e0ull; rt_dispatch(c);

        uint32_t w8 = LD32(c->x[29] - 8ull);
        c->x[1] = (w8 == 0) ? 0x71072ee756ull : LD64(c->x[29] - 0x10ull);
        c->x[0] = c->sp + 8ull; c->x[2] = 1ull;
        c->pc = 0x7101238560ull; c->x[30] = 0x7101479404ull; rt_dispatch(c);

        c->x[0] = c->sp + 0x10ull; c->x[1] = c->x[29] - 0x20ull;
        c->pc = 0x7101119eecull; c->x[30] = 0x7101479410ull; rt_dispatch(c);

        c->x[0] = LD64(c->sp + 8ull); c->x[8] = c->sp + 0x20ull; c->x[1] = c->sp + 0x10ull; c->x[2] = 1ull;
        c->pc = 0x7101102990ull; c->x[30] = 0x7101479424ull; rt_dispatch(c);

        c->x[1] = c->sp + 0x20ull; c->x[0] = c->x[19];
        c->pc = 0x71010f77dcull; c->x[30] = 0x7101479430ull; rt_dispatch(c);

        c->x[0] = LD64(c->sp + 0x20ull);
        if (c->x[0] != 0) {
            c->pc = LD64(LD64(c->x[0]) + 0x18ull); c->x[30] = 0x7101479444ull; rt_dispatch(c);
        }
        c->x[0] = LD64(c->x[29] - 0x20ull);
        if (c->x[0] != 0) {
            c->pc = 0x71010b70f8ull; c->x[30] = 0x7101479450ull; rt_dispatch(c);
        }
        c->x[0] = LD64(c->x[29] - 0x10ull);
        if (c->x[0] != 0) {
            c->pc = 0x71010b70f8ull; c->x[30] = 0x710147945cull; rt_dispatch(c);
        }
        pc = 0x7101479200ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101308e98ull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x148ull);
        c->x[30] = 0x7101308ec0ull;
        rt_dispatch(c);
        uint8_t w8 = LD8(c->x[20] + 0x28ull);
        if (!(w8 & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        int64_t off8 = (int64_t)(int32_t)LD32(c->x[19]);
        ST32(c->x[19], (uint32_t)off8 + 8u);
        uint8_t w9 = LD8(c->x[25]);
        if (!(w9 & 4u)) {
            c->x[0] = LD64((uint64_t)((int64_t)LD64(c->x[24]) + off8));
            c->pc = 0x710130c8c0ull;
            c->x[30] = 0x7101308ef8ull;
            rt_dispatch(c);
        }
        pc = 0x710130a060ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013090a4ull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x150ull);
        c->x[30] = 0x71013090ccull;
        rt_dispatch(c);
        uint8_t w8 = LD8(c->x[20] + 0x28ull);
        if (!(w8 & 4u)) {
            pc = 0x710130a158ull;
        } else {
            uint32_t cur = LD32(c->x[19]);
            c->x[8] = cur;
            ST32(c->x[19], cur + 8u);
            uint64_t f25 = LD64(c->x[25]);
            c->x[8] = f25;
            pc = !(f25 & 1u) ? 0x710130a17cull : 0x71013090e8ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7103db1b20ull) {
        ST8(c->x[19] + 0x20ull, (uint8_t)c->x[8]);
        c->x[0] = 1u;
        pc = 0x7103db1c8cull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309dccull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp;
        c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x148ull);
        c->x[30] = 0x7101309df4ull;
        rt_dispatch(c);
        uint8_t w8 = LD8(c->x[20] + 0x28ull);
        if (!(w8 & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        int64_t off8 = (int64_t)(int32_t)LD32(c->x[19]);
        ST32(c->x[19], (uint32_t)off8 + 8u);
        uint8_t w9 = LD8(c->x[25]);
        if (!(w9 & 4u)) {
            c->x[0] = LD64((uint64_t)((int64_t)LD64(c->x[24]) + off8));
            c->pc = 0x710130c8c0ull;
            c->x[30] = 0x7101309e2cull;
            rt_dispatch(c);
        }
        c->x[22] = 0x63u;
        pc = 0x710130a060ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309aecull) {
        uint64_t vt21 = LD64(c->x[21]);
        c->x[0] = c->x[21]; c->x[1] = c->x[19]; c->x[2] = c->x[20];
        c->pc = LD64(vt21 + 0x318ull);
        c->x[30] = 0x7101309b04ull;
        rt_dispatch(c);
        uint64_t w8 = LD64(c->x[20] + 0x28ull);
        c->x[8] = w8;
        if (!(w8 & 1u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST32(c->sp, LD32((uint64_t)((int64_t)LD64(c->x[24]) + off)));
        }
        uint64_t x9 = LD64(c->x[20] + 8ull);
        uint64_t x10 = LD64(x9), x12 = LD64(x9 + 8ull);
        c->x[9] = x9; c->x[10] = x10; c->x[12] = x12; c->x[11] = x10 + 4ull;
        if (x10 + 4ull <= x12) {
            pc = 0x710130a524ull;
        } else if ((w8 >> 16) & 1u) {
            pc = 0x710130ae28ull;
        } else {
            uint64_t vt = LD64(c->x[20]);
            c->x[1] = c->sp; c->x[0] = c->x[20]; c->x[2] = 4u;
            c->pc = LD64(vt + 0x188ull);
            c->x[30] = 0x7101309b4cull;
            rt_dispatch(c);
            pc = 0x710130ae34ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309160ull) {
        uint64_t vt = LD64(c->x[21]);
        c->x[0] = c->x[21]; c->x[1] = c->x[19]; c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull); c->x[30] = 0x7101309178ull; rt_dispatch(c);
        vt = LD64(c->x[21]);
        c->x[0] = c->x[21]; c->x[1] = c->x[19]; c->x[2] = c->x[20];
        c->pc = LD64(vt + 0x318ull); c->x[30] = 0x7101309190ull; rt_dispatch(c);
        c->x[22] = 0x6bu;
        pc = 0x710130a078ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710130966cull) {
        int32_t w10 = (int32_t)LD32(c->x[20] + 0x44ull);
        c->x[10] = (uint32_t)w10;
        if (w10 < 0x3ec) {
            pc = 0x710130a340ull;
        } else {
            uint64_t f10 = LD64(c->x[25]);
            if (!(f10 & 1u)) {
                int64_t off = (int64_t)(int32_t)c->x[8];
                ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
            }
            uint64_t x8 = LD64(c->x[20] + 8ull);
            uint64_t x9 = LD64(x8), x11 = LD64(x8 + 8ull);
            c->x[8] = x8; c->x[9] = x9; c->x[11] = x11;
            c->x[12] = x9 + 8ull; c->x[10] = f10;
            if (x9 + 8ull <= x11) {
                pc = 0x710130acccull;
            } else if ((f10 >> 16) & 1u) {
                pc = 0x710130b6d4ull;
            } else {
                uint64_t vt = LD64(c->x[20]);
                c->x[1] = c->sp; c->x[0] = c->x[20]; c->x[2] = 8u;
                c->pc = LD64(vt + 0x188ull);
                c->x[30] = 0x71013096b8ull;
                rt_dispatch(c);
                pc = 0x710130b6e0ull;
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71013095d8ull) {
        int32_t w10 = (int32_t)LD32(c->x[20] + 0x44ull);
        c->x[10] = (uint32_t)w10;
        if (w10 < 0x3ec) {
            pc = 0x710130a2fcull;
        } else {
            uint8_t b10 = LD8(c->x[25]);
            c->x[10] = b10;
            if (!(b10 & 1u)) {
                pc = 0x710130ac24ull;
            } else {
                c->x[1] = c->sp; c->x[0] = c->x[20];
                c->pc = 0x7101123d30ull; c->x[30] = 0x71013095f8ull; rt_dispatch(c);
                uint8_t b8 = LD8(c->x[20] + 0x28ull);
                c->x[8] = b8;
                pc = !(b8 & 4u) ? 0x710130ac40ull : 0x7101309600ull;
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309bc8ull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp; c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x150ull); c->x[30] = 0x7101309bf0ull; rt_dispatch(c);
        uint8_t w8 = LD8(c->x[20] + 0x28ull);
        if (!(w8 & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        uint32_t next_off = LD32(c->x[19]) + 8u;
        ST64(c->sp, 0ull);
        ST32(c->x[19], next_off);
        uint8_t w9 = LD8(c->x[25]);
        if (!(w9 & 1u)) {
            ST64(c->sp, LD64((uint64_t)((int64_t)LD64(c->x[24]) + (int64_t)(int32_t)next_off)));
        }
        vt = LD64(c->x[20]);
        c->x[1] = c->sp; c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x150ull); c->x[30] = 0x7101309c40ull; rt_dispatch(c);
        w8 = LD8(c->x[20] + 0x28ull);
        c->x[8] = w8;
        if (!(w8 & 4u)) {
            pc = 0x710130a588ull;
        } else {
            uint32_t cur = LD32(c->x[19]);
            c->x[8] = cur;
            ST32(c->x[19], cur + 8u);
            uint64_t f25 = LD64(c->x[25]);
            c->x[8] = f25;
            pc = !(f25 & 1u) ? 0x710130a5acull : 0x7101309c5cull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7101309ec4ull) {
        uint64_t f10 = LD64(c->x[25]);
        c->x[10] = f10;
        uint32_t x12 = 0x01000004u;
        uint32_t x11 = ~(uint32_t)f10;
        c->x[12] = x12;
        c->x[11] = x11;
        if ((x11 & x12) != 0) {
            pc = 0x710130a60cull;
        } else {
            if (!(f10 & 1u)) {
                int64_t off = (int64_t)(int32_t)c->x[8];
                ST8(c->sp, LD8((uint64_t)((int64_t)c->x[9] + off)));
            }
            uint64_t x8 = LD64(c->x[20] + 8ull);
            uint64_t x9 = LD64(x8), x11_2 = LD64(x8 + 8ull);
            c->x[8] = x8; c->x[9] = x9; c->x[11] = x11_2; c->x[10] = x9 + 1ull;
            if (x9 + 1ull <= x11_2) {
                pc = 0x710130b0a0ull;
            } else {
                uint64_t vt = LD64(c->x[20]);
                c->x[1] = c->sp; c->x[0] = c->x[20]; c->x[2] = 1u;
                c->pc = LD64(vt + 0x188ull);
                c->x[30] = 0x7101309f14ull;
                rt_dispatch(c);
                pc = 0x710130b0acull;
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7104daff2cull || pc == 0x7104daff44ull)) {
        if (pc == 0x7104daff2cull) c->x[9] = (uint32_t)c->x[11];
        c->x[8] = (uint32_t)c->x[11];
        pc = 0x7104daff48ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710130b63cull) {
        uint8_t w10 = LD8(c->x[25]);
        ST64(c->sp, 0ull);
        if (!(w10 & 1u)) {
            int64_t off = (int64_t)(int32_t)c->x[8];
            ST64(c->sp, LD64((uint64_t)((int64_t)c->x[9] + off)));
        }
        uint64_t vt = LD64(c->x[20]);
        c->x[1] = c->sp; c->x[0] = c->x[20];
        c->pc = LD64(vt + 0x148ull); c->x[30] = 0x710130b664ull; rt_dispatch(c);
        uint8_t w8 = LD8(c->x[20] + 0x28ull);
        if (!(w8 & 4u)) {
            int64_t off = (int64_t)(int32_t)LD32(c->x[19]);
            ST64((uint64_t)((int64_t)LD64(c->x[24]) + off), LD64(c->sp));
        }
        int64_t off8 = (int64_t)(int32_t)LD32(c->x[19]);
        ST32(c->x[19], (uint32_t)off8 + 8u);
        uint8_t w9 = LD8(c->x[25]);
        if (!(w9 & 4u)) {
            c->x[0] = LD64((uint64_t)((int64_t)LD64(c->x[24]) + off8));
            c->pc = 0x710130c8c0ull; c->x[30] = 0x710130b69cull; rt_dispatch(c);
        }
        pc = 0x710130b69cull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7104110d98ull) {
        if ((int32_t)c->x[28] >= (int32_t)c->x[20]) {
            pc = 0x7104110f3cull;
        } else {
            c->x[9] = LD64(c->x[8] + ((uint64_t)(uint32_t)c->x[28] << 3));
            pc = ((int32_t)c->x[27] < (int32_t)c->x[20]) ? 0x7104110f48ull : 0x7104110dacull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710697e870ull) {
        if ((uint32_t)c->x[11] == 0x110000u) {
            ST64(c->x[19] + 0x10ull, c->x[9]);
            c->x[0] = LD64(c->x[19] + 0x40ull);
            ST32(c->x[9] + ((uint64_t)(int64_t)(int32_t)c->x[14] << 2), 0x110000u);
            uint32_t w10 = (uint32_t)c->x[14] + 1u;
            c->x[10] = w10;
            ST64(c->x[19] + 0x30ull, c->x[8]);
            uint32_t w8 = LD32(c->x[19] + 0x18ull);
            uint32_t w9 = LD32(c->x[19] + 0x38ull);
            c->x[8] = w8; c->x[9] = w9;
            ST32(c->x[19] + 24ull, w9);
            ST32(c->x[19] + 28ull, w10);
            ST32(c->x[19] + 0x38ull, w8);
            if (c->x[0] != 0) {
                c->pc = 0x7106923c20ull;
                c->x[30] = 0x710697e91cull;
                rt_dispatch(c);
                ST64(c->x[19] + 0x40ull, 0ull);
                ST32(c->x[19] + 0x48ull, 0u);
            }
            pc = 0x710697e924ull;
        } else {
            c->x[11] = LD32(c->x[8] + ((uint64_t)(int64_t)(int32_t)c->x[12] << 2));
            c->x[12] = (uint32_t)c->x[12] + 1u;
            c->x[15] = LD32(c->x[20] + ((uint64_t)(int64_t)(int32_t)c->x[13] << 2));
            c->x[13] = (uint32_t)c->x[13] + 1u;
            c->x[21] = 1u;
            pc = 0x710697e710ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710697f260ull) {
        if ((int32_t)c->x[15] < (int32_t)c->x[11]) {
            c->x[21] = 0u;
            c->x[15] = LD32(c->x[20] + ((uint64_t)(int64_t)(int32_t)c->x[14] << 2));
            c->x[14] = (uint32_t)c->x[14] + 1u;
            pc = 0x710697f204ull;
        } else if ((int32_t)c->x[11] < (int32_t)c->x[15]) {
            ST32(c->x[9] + ((uint64_t)(int64_t)(int32_t)c->x[12] << 2), (uint32_t)c->x[11]);
            c->x[12] = (uint32_t)c->x[12] + 1u;
            c->x[11] = LD32(c->x[8] + ((uint64_t)(int64_t)(int32_t)c->x[13] << 2));
            c->x[13] = (uint32_t)c->x[13] + 1u;
            c->x[21] = 3u;
            pc = 0x710697f204ull;
        } else if ((uint32_t)c->x[11] == 0x110000u) {
            ST64(c->x[19] + 0x10ull, c->x[9]);
            c->x[0] = LD64(c->x[19] + 0x40ull);
            ST32(c->x[9] + ((uint64_t)(int64_t)(int32_t)c->x[12] << 2), 0x110000u);
            uint32_t w10 = (uint32_t)c->x[12] + 1u;
            c->x[10] = w10;
            ST64(c->x[19] + 0x30ull, c->x[8]);
            uint32_t w8 = LD32(c->x[19] + 0x18ull);
            uint32_t w9 = LD32(c->x[19] + 0x38ull);
            c->x[8] = w8; c->x[9] = w9;
            ST32(c->x[19] + 24ull, w9);
            ST32(c->x[19] + 28ull, w10);
            ST32(c->x[19] + 0x38ull, w8);
            if (c->x[0] != 0) {
                c->pc = 0x7106923c20ull;
                c->x[30] = 0x710697f38cull;
                rt_dispatch(c);
                ST64(c->x[19] + 0x40ull, 0ull);
                ST32(c->x[19] + 0x48ull, 0u);
            }
            pc = 0x710697f394ull;
        } else {
            c->x[11] = LD32(c->x[8] + ((uint64_t)(int64_t)(int32_t)c->x[13] << 2));
            c->x[13] = (uint32_t)c->x[13] + 1u;
            c->x[15] = LD32(c->x[20] + ((uint64_t)(int64_t)(int32_t)c->x[14] << 2));
            c->x[14] = (uint32_t)c->x[14] + 1u;
            c->x[21] = 1u;
            pc = 0x710697f204ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710697f240ull || pc == 0x710697f270ull)) {
        int is_240 = (pc == 0x710697f240ull);
        if ((int32_t)c->x[11] < (int32_t)c->x[15]) {
            if (is_240) {
                pc = 0x710697f1f8ull;
            } else {
                ST32(c->x[9] + ((uint64_t)(int64_t)(int32_t)c->x[12] << 2), (uint32_t)c->x[11]);
                c->x[12] = (uint32_t)c->x[12] + 1u;
                c->x[11] = LD32(c->x[8] + ((uint64_t)(int64_t)(int32_t)c->x[13] << 2));
                c->x[13] = (uint32_t)c->x[13] + 1u;
                c->x[21] = 2u;
                pc = 0x710697f204ull;
            }
        } else if ((int32_t)c->x[15] < (int32_t)c->x[11]) {
            ST32(c->x[9] + ((uint64_t)(int64_t)(int32_t)c->x[12] << 2), (uint32_t)c->x[15]);
            c->x[12] = (uint32_t)c->x[12] + 1u;
            c->x[15] = LD32(c->x[20] + ((uint64_t)(int64_t)(int32_t)c->x[14] << 2));
            c->x[14] = (uint32_t)c->x[14] + 1u;
            c->x[21] = is_240 ? 3u : 1u;
            pc = 0x710697f204ull;
        } else if ((uint32_t)c->x[11] == 0x110000u) {
            ST64(c->x[19] + 0x10ull, c->x[9]);
            c->x[0] = LD64(c->x[19] + 0x40ull);
            ST32(c->x[9] + ((uint64_t)(int64_t)(int32_t)c->x[12] << 2), 0x110000u);
            uint32_t w10 = (uint32_t)c->x[12] + 1u;
            c->x[10] = w10;
            ST64(c->x[19] + 0x30ull, c->x[8]);
            uint32_t w8 = LD32(c->x[19] + 0x18ull);
            uint32_t w9 = LD32(c->x[19] + 0x38ull);
            c->x[8] = w8; c->x[9] = w9;
            ST32(c->x[19] + 24ull, w9);
            ST32(c->x[19] + 28ull, w10);
            ST32(c->x[19] + 0x38ull, w8);
            if (c->x[0] != 0) {
                c->pc = 0x7106923c20ull;
                c->x[30] = 0x710697f38cull;
                rt_dispatch(c);
                ST64(c->x[19] + 0x40ull, 0ull);
                ST32(c->x[19] + 0x48ull, 0u);
            }
            pc = 0x710697f394ull;
        } else {
            if (!is_240) {
                ST32(c->x[9] + ((uint64_t)(int64_t)(int32_t)c->x[12] << 2), (uint32_t)c->x[11]);
                c->x[12] = (uint32_t)c->x[12] + 1u;
                c->x[21] = 0u;
            } else {
                c->x[21] = 2u;
            }
            c->x[11] = LD32(c->x[8] + ((uint64_t)(int64_t)(int32_t)c->x[13] << 2));
            c->x[13] = (uint32_t)c->x[13] + 1u;
            c->x[15] = LD32(c->x[20] + ((uint64_t)(int64_t)(int32_t)c->x[14] << 2));
            c->x[14] = (uint32_t)c->x[14] + 1u;
            pc = 0x710697f204ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106a40154ull) {
        uint32_t v = LD32(LD64(c->x[19] + 0x8ull));
        c->nzcv = (v == 0) ? 0x60000000ull : (((int32_t)v < 0) ? 0xa0000000ull : 0x20000000ull);
        c->x[8] = 0x18000000u;
        pc = 0x7106a41508ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106a41af4ull) {
        c->x[1] = (uint64_t)(int64_t)(int32_t)c->x[8];
        c->x[2] = (uint32_t)c->x[21];
        c->pc = 0x7106a1f6e0ull;
        c->x[30] = 0x7106a41b00ull;
        rt_dispatch(c);
        pc = 0x7106a41b00ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7106a41598ull || pc == 0x7106a415acull || pc == 0x7106a415d4ull)) {
        if (pc == 0x7106a41598ull) {
            c->x[2] = (uint32_t)c->x[9] & 0xffffffu;
            c->x[1] = 0x32u;
            c->x[0] = c->x[19];
            c->pc = 0x7106a42bc4ull; c->x[30] = 0x7106a415a8ull; rt_dispatch(c);
        } else if (pc == 0x7106a415acull) {
            c->x[2] = (uint32_t)c->x[9] & 0xffffffu;
            c->x[1] = 0x32u;
            c->x[0] = c->x[19];
            c->pc = 0x7106a43678ull; c->x[30] = 0x7106a415bcull; rt_dispatch(c);
            c->x[1] = (uint64_t)(int64_t)(int32_t)c->x[0];
            c->x[0] = LD64(LD64(c->x[19] + 0x10ull) + 0x20ull);
            c->x[2] = (uint32_t)c->x[20];
            c->pc = 0x7106a1f6e0ull; c->x[30] = 0x7106a415d4ull; rt_dispatch(c);
        }
        c->x[0] = c->x[19];
        c->x[1] = 1u;
        c->x[22] = 1u;
        c->pc = 0x7106a41760ull; c->x[30] = 0x7106a415e4ull; rt_dispatch(c);
        c->x[2] = (uint32_t)c->x[0];
        c->x[1] = 0x33u;
        c->x[0] = c->x[19];
        c->pc = 0x7106a42bc4ull; c->x[30] = 0x7106a415f4ull; rt_dispatch(c);
        pc = 0x7106a41518ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7105299cecull) {
        c->pc = 0x71013d7ce0ull; c->x[30] = 0x7105299cf0ull; rt_dispatch(c);
        c->x[1] = 0x710726c1b2ull;
        c->x[21] = c->x[0];
        c->pc = 0x710149b4c4ull; c->x[30] = 0x7105299d00ull; rt_dispatch(c);
        c->pc = 0x7104fb4ac0ull; c->x[30] = 0x7105299d04ull; rt_dispatch(c);
        c->x[1] = c->x[0];
        c->x[0] = c->sp + 0x20ull;
        c->pc = 0x710149b47cull; c->x[30] = 0x7105299d10ull; rt_dispatch(c);
        c->x[0] = c->sp + 0x20ull;
        ST64(c->sp + 0x28ull, c->x[21]);
        c->pc = 0x7101498f30ull; c->x[30] = 0x7105299d1cull; rt_dispatch(c);
        uint64_t x8 = LD64(c->sp + 0x60ull);
        c->x[21] = c->x[0];
        if (x8 != 0) {
            uint64_t s88 = LD64(c->sp + 0x88ull);
            uint64_t s8 = LD64(c->sp + 0x8ull);
            c->x[0] = (s88 == 0) ? s8 : s88;
            c->pc = LD64(LD64(c->x[0]) + 0x10ull);
            c->x[30] = 0x7105299d44ull;
            rt_dispatch(c);
        }
        c->x[0] = LD64(c->x[19]);
        c->pc = 0x7105297d70ull; c->x[30] = 0x7105299d4cull; rt_dispatch(c);
        float f0;
        uint32_t u0 = (uint32_t)c->x[0];
        memcpy(&f0, &u0, 4);
        int32_t i0 = (int32_t)f0;
        ST32(c->x[21] + 0x40ull, (uint32_t)i0);
        ST32(c->x[21] + 0x4cull, (uint32_t)i0);
        ST8(c->x[21] + 0x59ull, 1u);
        c->x[1] = LD64(c->x[19]);
        c->x[2] = c->x[21];
        c->x[0] = LD64(c->sp + 0x18ull);
        c->pc = 0x7105171940ull; c->x[30] = 0x7105299ddcull; rt_dispatch(c);
        pc = 0x7105299ddcull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7105299c7cull) {
        c->pc = 0x71013d7ce0ull; c->x[30] = 0x7105299c80ull; rt_dispatch(c);
        c->x[1] = 0x710726c1b2ull;
        c->x[21] = c->x[0];
        c->pc = 0x710149b4c4ull; c->x[30] = 0x7105299c90ull; rt_dispatch(c);
        c->pc = 0x7104fb4c00ull; c->x[30] = 0x7105299c94ull; rt_dispatch(c);
        c->x[1] = c->x[0];
        c->x[0] = c->sp + 0x20ull;
        c->pc = 0x710149b47cull; c->x[30] = 0x7105299ca0ull; rt_dispatch(c);
        c->x[0] = c->sp + 0x20ull;
        ST64(c->sp + 0x28ull, c->x[21]);
        c->pc = 0x7101498f30ull; c->x[30] = 0x7105299cacull; rt_dispatch(c);
        uint64_t x8 = LD64(c->sp + 0x60ull);
        c->x[21] = c->x[0];
        if (x8 != 0) {
            uint64_t s88 = LD64(c->sp + 0x88ull);
            uint64_t s8 = LD64(c->sp + 0x8ull);
            c->x[0] = (s88 == 0) ? s8 : s88;
            c->pc = LD64(LD64(c->x[0]) + 0x10ull);
            c->x[30] = 0x7105299cd4ull;
            rt_dispatch(c);
        }
        c->x[0] = LD64(c->x[19]);
        c->pc = 0x7105297d70ull; c->x[30] = 0x7105299cdcull; rt_dispatch(c);
        float f0;
        uint32_t u0 = (uint32_t)c->x[0];
        memcpy(&f0, &u0, 4);
        int32_t i0 = (int32_t)f0;
        ST32(c->x[21] + 0x30ull, (uint32_t)i0);
        c->x[1] = LD64(c->x[19]);
        c->x[2] = c->x[21];
        c->x[0] = LD64(c->sp + 0x18ull);
        c->pc = 0x7105171940ull; c->x[30] = 0x7105299ddcull; rt_dispatch(c);
        pc = 0x7105299ddcull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7105299d68ull) {
        c->pc = 0x71013d7ce0ull; c->x[30] = 0x7105299d6cull; rt_dispatch(c);
        c->x[1] = 0x710726c1b2ull;
        c->x[21] = c->x[0];
        c->pc = 0x710149b4c4ull; c->x[30] = 0x7105299d7cull; rt_dispatch(c);
        c->pc = 0x7104fb4960ull; c->x[30] = 0x7105299d80ull; rt_dispatch(c);
        c->x[1] = c->x[0];
        c->x[0] = c->sp + 0x20ull;
        c->pc = 0x710149b47cull; c->x[30] = 0x7105299d8cull; rt_dispatch(c);
        c->x[0] = c->sp + 0x20ull;
        ST64(c->sp + 0x28ull, c->x[21]);
        c->pc = 0x7101498f30ull; c->x[30] = 0x7105299d98ull; rt_dispatch(c);
        uint64_t x8 = LD64(c->sp + 0x60ull);
        c->x[21] = c->x[0];
        if (x8 != 0) {
            uint64_t s88 = LD64(c->sp + 0x88ull);
            uint64_t s8 = LD64(c->sp + 0x8ull);
            c->x[0] = (s88 == 0) ? s8 : s88;
            c->pc = LD64(LD64(c->x[0]) + 0x10ull);
            c->x[30] = 0x7105299dc0ull;
            rt_dispatch(c);
        }
        c->x[0] = LD64(c->x[19]);
        c->pc = 0x7105297d70ull; c->x[30] = 0x7105299dc8ull; rt_dispatch(c);
        ST32(c->x[21] + 0x30ull, (uint32_t)c->x[0]);
        c->x[1] = LD64(c->x[19]);
        c->x[2] = c->x[21];
        c->x[0] = LD64(c->sp + 0x18ull);
        c->pc = 0x7105171940ull; c->x[30] = 0x7105299ddcull; rt_dispatch(c);
        pc = 0x7105299ddcull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710428eb98ull) {
        ST8(c->x[8] + 1ull, 4u);
        pc = 0x710428eba0ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710428eba8ull) {
        c->x[0] = c->x[19] + 0x50ull;
        pc = 0x710428ebb0ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710428ebd0ull) {
        ST64(c->x[19] + 0x148ull, 0ull);
        c->x[0] = c->x[19];
        c->x[19] = LD64(c->sp + 0x10ull);
        c->x[29] = LD64(c->sp);
        c->x[30] = LD64(c->sp + 8ull);
        c->sp += 32ull;
        pc = 0x710428efa0ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b401c4ull) {
        c->x[23] = LD16(c->x[28]);
        c->x[8] = LD64(c->x[19] + 0x28ull);
        pc = 0x7106b401ccull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b40198ull) {
        uint32_t w2 = LD8(c->x[28] - 1ull);
        c->x[2] = w2;
        c->x[22] = c->x[1] + (uint64_t)w2;
        uint64_t x9 = LD64(c->x[19] + 0x48ull);
        c->x[9] = x9;
        if (c->x[22] > x9) {
            pc = 0x7106b402c0ull;
        } else if ((uint32_t)c->x[8] == 0x18u) {
            uint16_t off = LD16(c->x[28]);
            c->x[0] = c->x[21] + (uint64_t)off;
            c->pc = 0x7106e69250ull; c->x[30] = 0x7106b401c0ull; rt_dispatch(c);
            pc = 0x7106b40094ull;
        } else {
            pc = 0x7106b40094ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7106b400c8ull || pc == 0x7106b400d8ull || pc == 0x7106b400e4ull ||
                pc == 0x7106b400f4ull || pc == 0x7106b40108ull || pc == 0x7106b40124ull)) {
        uint64_t x9 = 0;
        uint32_t x10 = 0;
        if (pc == 0x7106b400c8ull) {
            x9 = __builtin_bswap16(LD16(c->x[1])); c->x[1] += 2ull; c->x[22] = c->x[1]; x10 = 16u;
        } else if (pc == 0x7106b400d8ull) {
            x9 = LD16(c->x[1]); c->x[1] += 2ull; c->x[22] = c->x[1]; x10 = 16u;
        } else if (pc == 0x7106b400e4ull) {
            x9 = __builtin_bswap32(LD32(c->x[1])); c->x[1] += 4ull; c->x[22] = c->x[1]; x10 = 0u;
        } else if (pc == 0x7106b400f4ull) {
            x9 = LD32(c->x[1]); c->x[1] += 4ull; c->x[22] = c->x[1]; x10 = 0u;
        } else if (pc == 0x7106b40108ull) {
            x9 = ((uint64_t)LD8(c->x[1]) << 16) | ((uint64_t)LD8(c->x[1] + 1ull) << 8) | LD8(c->x[1] + 2ull);
            c->x[22] = c->x[1] + 3ull; x10 = 8u;
        } else {
            x9 = ((uint64_t)LD8(c->x[1] + 2ull) << 16) | ((uint64_t)LD8(c->x[1] + 1ull) << 8) | LD8(c->x[1]);
            c->x[22] = c->x[1] + 3ull; x10 = 8u;
        }
        int32_t sx = ((int32_t)((uint32_t)x9 << (x10 & 31u))) >> (x10 & 31u);
        uint64_t val = ((uint32_t)c->x[8] & 1u) ? (uint64_t)(int64_t)sx : x9;
        c->x[8] = val;
        uint8_t sz = LD8(c->x[28] - 1ull);
        uint16_t off = LD16(c->x[28]);
        c->x[10] = sz;
        c->x[9] = off;
        if (sz == 4u) { ST32(c->x[21] + off, (uint32_t)val); pc = 0x7106b40094ull; }
        else if (sz == 2u) { ST16(c->x[21] + off, (uint32_t)val); pc = 0x7106b40094ull; }
        else if (sz == 1u) { ST8(c->x[21] + off, (uint32_t)val); pc = 0x7106b40094ull; }
        else { pc = 0x7106b40090ull; }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b8ffe0ull) {
        uint64_t ptr = LD64(c->x[29] + 0x288ull) + c->x[24];
        uint32_t x13 = LD32(c->x[29] + 0x20ull);
        uint32_t x12 = (uint32_t)c->x[12] - x13 + 1u;
        uint32_t x9 = LD8(ptr + 1ull);
        c->x[9] = x9; c->x[13] = x13; c->x[12] = x12;
        if (x9 >= x12) { pc = 0x7106b9317cull; }
        else if (x9 == 0u) { pc = 0x7106b916a8ull; }
        else if (x9 >= 4u) { pc = 0x7106b915fcull; }
        else { c->x[12] = 1u; pc = 0x7106b9166cull; }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b8fd64ull) {
        if (LD32(c->x[29] + 0x278ull) == 3u) {
            c->x[9] = 3u;
            pc = 0x7106b931e8ull;
        } else {
            uint64_t x8 = LD64(c->x[29] + 0x2d0ull);
            uint32_t x11 = LD32(c->x[29] + 0x2c8ull);
            uint64_t x12 = x8 + (uint64_t)x11 * 0x28ull;
            uint64_t x10 = LD64(c->x[23]);
            if (x11 != 0) {
                while (x8 < x12 && LD32(x8 + 0x18ull) != (uint32_t)x10) x8 += 0x28ull;
            }
            if (x8 == x12) {
                uint32_t cap = LD32(c->x[29] + 0x2ccull);
                if (x11 >= cap) {
                    c->x[8] = x8; c->x[10] = x10; c->x[11] = x11; c->x[12] = cap;
                    pc = 0x7106b931f0ull;
                    fn = dispatch_lookup(pc);
                    fn(c);
                    return;
                }
                x11 += 1u;
                ST32(c->x[29] + 0x2c8ull, x11);
            }
            if ((x10 >> 16) != 0) {
                c->x[8] = x8; c->x[10] = x10; c->x[11] = x10 >> 16;
                pc = 0x7106b931f0ull;
                fn = dispatch_lookup(pc);
                fn(c);
                return;
            }
            ST32(x8, (uint32_t)c->x[9]);
            ST32(x8 + 0x18ull, (uint32_t)x10);
            uint64_t x9 = LD64(c->x[29] + 0x288ull);
            ST64(x8 + 0x20ull, 0ull);
            ST64(x8 + 0x8ull, x9 + 1ull);
            ST16(x8 + 0x1cull, 1u);
            if ((uint32_t)x10 > LD32(c->x[29] + 0x2e8ull)) ST32(c->x[29] + 0x2e8ull, (uint32_t)x10);
            uint64_t end = LD64(c->x[29] + 0x290ull);
            for (;;) {
                x9 += (uint64_t)(int64_t)(int32_t)c->x[25];
                ST64(c->x[29] + 0x288ull, x9);
                if (x9 >= end) { c->x[9] = x9; c->x[10] = end; pc = 0x7106b93190ull; break; }
                uint8_t x11_b = LD8(c->x[24] + x9);
                ST8(c->x[29] + 0x298ull, x11_b);
                int32_t x25_s = (int8_t)LD8(c->x[4] + x11_b);
                c->x[25] = (uint32_t)x25_s;
                ST32(c->x[29] + 0x29cull, (uint32_t)x25_s);
                if ((x11_b & 0xfe) == 0x40) {
                    if (x9 + 1ull >= end) { c->x[9] = x9; c->x[10] = end; c->x[11] = x11_b; c->x[12] = x9 + 1ull; pc = 0x7106b93190ull; break; }
                    x25_s = 2 - (int32_t)LD8(c->x[24] + x9 + 1ull) * x25_s;
                    c->x[25] = (uint32_t)x25_s;
                    ST32(c->x[29] + 0x29cull, (uint32_t)x25_s);
                }
                uint64_t nxt = x9 + (uint64_t)(int64_t)x25_s;
                if (nxt > end) { c->x[9] = x9; c->x[10] = end; c->x[11] = x11_b; c->x[12] = nxt; pc = 0x7106b93190ull; break; }
                c->x[0] = 0x89u;
                c->x[8] = x8; c->x[9] = x9; c->x[10] = end; c->x[11] = x11_b; c->x[12] = nxt;
                if (x11_b == 0x2c || x11_b == 0x89) { pc = 0x7106b93194ull; break; }
                if (x11_b == 0x2d) { pc = 0x7106b90a38ull; break; }
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b90a90ull) {
        uint64_t x8 = LD64(c->x[23]);
        c->x[8] = x8;
        if ((x8 >> 63) & 1) {
            pc = 0x7106b90b24ull;
        } else {
            ST32(c->x[29] + 0x268ull, (uint32_t)(x8 & 0xffffu));
            uint32_t w0 = LD32(c->x[29] + 0x18ull);
            c->x[0] = w0;
            pc = (w0 != 0) ? 0x7106b90b2cull : 0x7106b92264ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b90884ull) {
        uint64_t x8 = LD64(c->x[23]);
        uint32_t x9 = (uint32_t)x8 & 0xffu;
        c->x[8] = x8; c->x[9] = x9;
        if (x9 == 0xffu) {
            pc = 0x7106b91548ull;
        } else {
            if (x9 != 0u) {
                if ((x8 >> 8) & 1) { if (x9 >= LD16(c->x[29] + 0x1d8ull)) ST8(c->x[29] + 0x265ull, 1u); }
                if ((x8 >> 9) & 1) { if (LD8(c->x[29] + 0x211ull) != 0) ST8(c->x[29] + 0x265ull, 1u); }
                if ((x8 >> 10) & 1) { if (LD8(c->x[29] + 0x212ull) != 0) ST8(c->x[29] + 0x265ull, 1u); }
                if ((x8 >> 11) & 1) { if (x9 < LD16(c->x[29] + 0x1d8ull)) ST8(c->x[29] + 0x265ull, 0u); }
                if ((x8 >> 12) & 1) { if (LD8(c->x[29] + 0x211ull) != 0) ST8(c->x[29] + 0x265ull, 0u); }
                if (!((x8 >> 13) & 1) || LD8(c->x[29] + 0x212ull) == 0) {
                    pc = 0x7106b90b24ull;
                    fn = dispatch_lookup(pc);
                    fn(c);
                    return;
                }
            }
            c->x[8] = 0u;
            ST8(c->x[29] + 0x265ull, 0u);
            uint32_t w0 = LD32(c->x[29] + 0x18ull);
            c->x[0] = w0;
            pc = (w0 != 0) ? 0x7106b90b2cull : 0x7106b92264ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b900d4ull) {
        uint64_t x1 = LD64(c->x[23]);
        uint64_t x8 = LD64(c->x[29] + 0x2a8ull);
        c->x[1] = x1; c->x[8] = x8;
        if (x1 >= x8) {
            pc = 0x7106b911d8ull;
        } else {
            c->pc = LD64(c->x[29] + 0x410ull);
            c->x[0] = c->x[29];
            c->x[30] = 0x7106b900f0ull;
            rt_dispatch(c);
            c->x[4] = 0x71076c1128ull;
            ST64(c->x[23], c->x[0]);
            uint32_t w0 = LD32(c->x[29] + 0x18ull);
            c->x[0] = w0;
            pc = (w0 != 0) ? 0x7106b90b2cull : 0x7106b92264ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b8ec20ull) {
        uint64_t x9 = c->x[29] + (c->x[20] << 3) - 0x150ull;
        c->x[8] = LD64(c->x[29] + 0x3d8ull);
        c->x[1] = LD64(c->x[23]);
        c->x[0] = c->x[29];
        c->x[2] = LD64(x9);
        c->pc = c->x[8]; c->x[30] = 0x7106b8ec3cull; rt_dispatch(c);
        c->x[4] = 0x71076c1128ull;
        ST64(c->x[23], c->x[0]);
        uint32_t w0 = LD32(c->x[29] + 0x18ull);
        c->x[0] = w0;
        pc = (w0 != 0) ? 0x7106b90b2cull : 0x7106b92264ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b900a0ull) {
        uint64_t x1 = LD64(c->x[23]);
        uint64_t x8 = LD64(c->x[29] + 0x2a8ull);
        c->x[1] = x1; c->x[8] = x8;
        if (x1 >= x8) {
            pc = 0x7106b90b1cull;
        } else {
            c->pc = LD64(c->x[29] + 0x418ull);
            c->x[0] = c->x[29];
            c->x[2] = LD64(c->x[23] + 8ull);
            c->x[30] = 0x7106b900c0ull;
            rt_dispatch(c);
            c->x[4] = 0x71076c1128ull;
            uint32_t w0 = LD32(c->x[29] + 0x18ull);
            c->x[0] = w0;
            pc = (w0 != 0) ? 0x7106b90b2cull : 0x7106b92264ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x7106b8fc6cull) {
        uint32_t x9_32 = LD32(c->x[29] + 0x2e8ull);
        uint64_t x10 = x9_32 + 1ull;
        uint64_t x8 = LD64(c->x[23]);
        if (x8 >= x10) {
            c->x[8] = x8; c->x[9] = x9_32; c->x[10] = x10;
            pc = 0x7106b931c8ull;
        } else {
            uint32_t x11 = LD32(c->x[29] + 0x2c8ull);
            uint64_t x9 = LD64(c->x[29] + 0x2d0ull);
            uint64_t entry = 0;
            if ((uint32_t)x10 == x11) {
                uint64_t cand = x9 + x8 * 0x28ull;
                if (LD32(cand + 0x18ull) == (uint32_t)x8) entry = cand;
            }
            if (!entry) {
                uint64_t end = x9 + (uint64_t)x11 * 0x28ull;
                while (x9 < end && LD32(x9 + 0x18ull) != (uint32_t)x8) x9 += 0x28ull;
                if (x9 == end) {
                    c->x[8] = x8; c->x[9] = x9; c->x[10] = x9;
                    pc = 0x7106b931c8ull;
                } else {
                    entry = x9;
                }
            }
            if (entry) {
                if (LD8(entry + 0x1cull) == 0) {
                    c->x[8] = 0; c->x[10] = entry;
                    pc = 0x7106b931c8ull;
                } else {
                    int32_t idx = (int32_t)LD32(c->x[29] + 0x2f0ull);
                    uint32_t cap = LD32(c->x[29] + 0x2f4ull);
                    if ((uint32_t)idx >= cap) {
                        c->x[8] = (uint64_t)(int64_t)idx; c->x[9] = cap; c->x[10] = entry;
                        pc = 0x7106b9317cull;
                    } else {
                        uint64_t slot = LD64(c->x[29] + 0x2f8ull) + ((int64_t)idx << 5);
                        ST32(slot, LD32(c->x[29] + 0x278ull));
                        ST64(slot + 0x18ull, entry);
                        uint64_t b = LD64(c->x[29] + 0x288ull) + 1ull;
                        ST64(slot + 0x8ull, b);
                        ST64(slot + 0x10ull, 1ull);
                        ST32(c->x[29] + 0x2f0ull, (uint32_t)(idx + 1));
                        uint32_t ty = LD32(entry);
                        c->x[8] = ty; c->x[9] = ty - 4u; c->x[10] = entry; c->x[11] = b; c->x[12] = 1ull;
                        pc = (ty == 0u || ty >= 4u) ? 0x7106b906d8ull : 0x7106b8fd28ull;
                    }
                }
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7106dbf480ull || pc == 0x7106dbf494ull || pc == 0x7106dbf4a8ull ||
                pc == 0x7106dbf4bcull || pc == 0x7106dbf4d4ull || pc == 0x7106dbf4ecull ||
                pc == 0x7106dbf504ull || pc == 0x7106dbf51cull)) {
        uint64_t base = LD64(c->x[20] + 0x178ull);
        if (pc == 0x7106dbf480ull) {
            ST64(c->x[21], base + 0x8ull); c->x[8] = base; pc = 0x7106dbf734ull;
        } else if (pc == 0x7106dbf494ull) {
            ST64(c->x[21], base + 0xcull); c->x[8] = base; pc = 0x7106dbf5c8ull;
        } else if (pc == 0x7106dbf4a8ull) {
            ST64(c->x[21], base + 0x10ull); c->x[8] = base; pc = 0x7106dbf5e0ull;
        } else if (pc == 0x7106dbf4bcull) {
            ST64(c->x[21], base + 0x14ull); c->x[8] = base + 0x2dull; pc = 0x7106dbea8cull;
        } else if (pc == 0x7106dbf4d4ull) {
            ST64(c->x[21], base + 0x18ull); c->x[8] = base + 0x2eull; pc = 0x7106dbea8cull;
        } else if (pc == 0x7106dbf4ecull) {
            ST64(c->x[21], base + 0x1cull); c->x[8] = base + 0x2full; pc = 0x7106dbea8cull;
        } else if (pc == 0x7106dbf504ull) {
            ST64(c->x[21], base + 0x20ull); c->x[8] = base + 0x30ull; pc = 0x7106dbea8cull;
        } else {
            ST64(c->x[21], base); c->x[8] = base; pc = 0x7106dbf77cull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc >= 0x7106dbf310ull && pc <= 0x7106dbf468ull) {
        if (pc >= 0x7106dbf3f0ull && ((pc - 0x7106dbf3f0ull) % 0x18ull) == 0) {
            uint64_t k = (pc - 0x7106dbf3f0ull) / 0x18ull;
            uint64_t base = LD64(c->x[20] + 0x158ull);
            ST64(c->x[21], base + 0x14ull + k * 4ull);
            c->x[8] = base + 0x31ull + k;
            pc = 0x7106dbea8cull;
        } else if (pc >= 0x7106dbf3a0ull && pc < 0x7106dbf3f0ull && ((pc - 0x7106dbf3a0ull) % 0x14ull) == 0) {
            uint64_t k = (pc - 0x7106dbf3a0ull) / 0x14ull;
            uint64_t base = LD64(c->x[20] + 0x158ull);
            ST64(c->x[21], base + 0x4ull + k * 4ull);
            c->x[8] = base + 0x2dull + k;
            pc = 0x7106dbea8cull;
        } else if (pc <= 0x7106dbf388ull && ((pc - 0x7106dbf310ull) % 0x18ull) == 0) {
            uint64_t k = (pc - 0x7106dbf310ull) / 0x18ull;
            uint64_t base = LD64(c->x[20] + 0x170ull);
            ST64(c->x[21], base + 0x10ull + k * 4ull);
            c->x[8] = base + 0x3cull + k;
            pc = 0x7106dbea8cull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc >= 0x7106dbf540ull && pc <= 0x7106dbf5a0ull && ((pc - 0x7106dbf540ull) % 0x18ull) == 0) {
        uint64_t k = (pc - 0x7106dbf540ull) / 0x18ull;
        uint64_t base = LD64(c->x[20] + 0x160ull);
        ST64(c->x[21], base + 0x4ull + k * 4ull);
        c->x[8] = base + 0x19ull + k;
        pc = 0x7106dbea8cull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710012032cull || pc == 0x7100120350ull)) {
        int is_vp8 = (pc == 0x710012032cull);
        ST8(c->sp + 0x18ull, 0x26u);
        ST32(c->sp + 0x28ull, is_vp8 ? 0x3870762eu : 0x3970762eu);
        uint64_t p = is_vp8 ? 0x710047f5f0ull : 0x710047583eull;
        ST64(c->sp + 25ull, LD64(p));
        ST64(c->sp + 33ull, LD64(p + 8ull));
        pc = 0x71001203c4ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710012037cull) {
        ST8(c->sp + 0x18ull, 0x1eu);
        uint64_t p = 0x7100473ba5ull;
        ST64(c->sp + 25ull, LD64(p));
        ST64(c->sp + 0x20ull, LD64(p + 7ull));
        pc = 0x71001203c4ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71001203a0ull) {
        c->x[9] = 0x7100480c79ull;
        ST8(c->sp + 0x18ull, 0x18u);
        ST32(c->sp + 33ull, 0x73696272u);
        pc = 0x71001203bcull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7106d609a0ull || pc == 0x7106d609bcull || pc == 0x7106d609d8ull)) {
        uint64_t off = (pc == 0x7106d609a0ull) ? 0x78ull : (pc == 0x7106d609bcull) ? 0x7cull : 0x80ull;
        uint32_t w9 = LD32(c->x[8] + 0xcull);
        uint32_t w10 = LD32(c->x[8] + 0x10ull);
        ST32(c->x[0] + off, (w10 - w9) + LD32(c->x[0] + off));
        c->x[0] = c->x[8];
        return;
    }
    if (!fn && pc == 0x7106d60a00ull) {
        c->x[2] = 1ull;
        pc = 0x7106d60740ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7106d60a48ull || pc == 0x7106d60a54ull || pc == 0x7106d60a60ull || pc == 0x7106d60a6cull)) {
        uint64_t off = (pc == 0x7106d60a48ull) ? 0x28ull :
                       (pc == 0x7106d60a54ull) ? 0x40ull :
                       (pc == 0x7106d60a60ull) ? 0x58ull : 0x70ull;
        c->x[0] = LD32(c->x[0] + off);
        return;
    }
    if (!fn && (pc == 0x7106da27e4ull || pc == 0x7106da27fcull)) {
        if (pc == 0x7106da27e4ull) {
            c->x[22] = LD64(c->x[20] + 0xb8ull);
            c->x[1] = LD64(c->x[20] + 0xc0ull);
            c->x[0] = c->x[22];
            c->pc = 0x7106d8f714ull; c->x[30] = 0x7106da27f0ull; rt_dispatch(c);
            c->x[1] = (uint32_t)c->x[0];
        } else {
            c->x[22] = LD64(c->x[20] + 0xb8ull);
            c->x[1] = LD32(c->x[20] + 0xc0ull);
        }
        if (c->x[22] == 0) {
            pc = 0x7106da2838ull;
        } else {
            c->x[0] = c->x[22];
            c->pc = 0x7106d8fbccull; c->x[30] = 0x7106da2810ull; rt_dispatch(c);
            pc = ((uint32_t)c->x[0] == 0) ? 0x7106da2838ull : 0x7106da2814ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7104adf46cull || pc == 0x7104adf474ull || pc == 0x7104adf478ull ||
                pc == 0x7104adf480ull || pc == 0x7104adf484ull || pc == 0x7104adf48cull ||
                pc == 0x7104adf494ull || pc == 0x7104adf49cull || pc == 0x7104adf4a0ull)) {
        uint32_t w8 = (uint32_t)c->x[8], w9 = (uint32_t)c->x[9];
        if (pc == 0x7104adf46cull)      { w8 += 1; }
        else if (pc == 0x7104adf474ull) { w8 += 1; w9 += 1; }
        else if (pc == 0x7104adf478ull || pc == 0x7104adf484ull) { w9 += 1; }
        else if (pc == 0x7104adf480ull) { w8 -= 1; w9 += 1; }
        else if (pc == 0x7104adf48cull) { w8 -= 1; }
        else if (pc == 0x7104adf494ull) { w8 -= 1; w9 -= 1; }
        else if (pc == 0x7104adf49cull) { w8 += 1; w9 -= 1; }
        else                            { w9 -= 1; }
        c->x[8] = w8; c->x[9] = w9;
        pc = 0x7104adf4a4ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x710469fee0ull) {
        uint8_t w8 = LD8(c->x[21] + 2ull);
        uint64_t x9 = LD64(LD64(c->x[19] + 0x18ull) + ((uint64_t)w8 << 3));
        uint32_t w10 = LD32(c->x[19] + 0x48ull);
        uint32_t w11 = w10 - 1u;
        c->x[8] = w8;
        c->x[9] = x9;
        c->x[10] = w10;
        c->x[11] = w11;
        if (w11 > 3u) {
            pc = 0x71046a16f8ull;
        } else {
            uint16_t w12 = LD16(c->x[21]);
            uint64_t x10 = LD64(LD64(c->x[19] + 0x50ull) + ((uint64_t)w12 << 3));
            c->x[12] = w12;
            c->x[10] = x10;
            if (w11 == 0) {
                c->x[10] = (uint64_t)((uint32_t)LD32(x10) >> 31);
                pc = 0x71046a1760ull;
            } else {
                uint16_t h = LD16(0x7107647102ull + ((uint64_t)w11 << 1));
                pc = 0x710469ff20ull + ((uint64_t)h << 2);
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x71046a6de4ull || pc == 0x71046a6df8ull)) {
        uint32_t w13 = LD32(c->x[12]);
        uint32_t w14 = LD32(c->x[12] + 4ull);
        uint64_t res = ((uint64_t)(w14 >> 30) & 2ull) | ((uint64_t)w13 >> 31);
        if (pc == 0x71046a6df8ull) {
            uint32_t w12 = LD32(c->x[12] + 8ull);
            res |= ((uint64_t)(w12 >> 29) & 4ull);
            c->x[13] = res;
            c->x[14] = (w14 >> 30) & 2u;
        } else {
            c->x[13] = w13;
        }
        c->x[12] = res;
        pc = 0x71046a6e18ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710469fc08ull || pc == 0x710469fc9cull)) {
        uint8_t w8 = LD8(c->x[21]);
        c->x[8] = w8;
        c->x[9] = c->x[21] + 2ull;
        if (w8 == 0) {
            pc = 0x71046a1644ull;
        } else {
            uint8_t w11_idx = LD8(c->x[21] + 1ull);
            uint64_t x12_base = LD64(c->x[19] + 0x18ull);
            uint64_t x10 = LD64(c->x[26]);
            uint8_t tbl_idx = LD8(LD64(x12_base + ((uint64_t)w11_idx << 3)));
            uint8_t v0[16];
            memcpy(v0, (const void *)(uintptr_t)(0x71076472c0ull + ((uint64_t)tbl_idx << 4)), 16);
            memcpy(&c->v[0], v0, 16);
            c->x[10] = x10;
            if (w8 == 1) {
                pc = 0x71046a1414ull;
            } else {
                uint64_t x12 = -(uint64_t)(w8 & 0xfe);
                uint64_t x11 = 0;
                uint64_t x13 = (uint64_t)w8 << 1;
                uint64_t x14 = c->x[21];
                do {
                    uint64_t src1 = LD64(x10 + ((uint64_t)LD16(x14 + 2ull) << 3));
                    x11 -= 2ull;
                    uint8_t in1[16], out1[16];
                    memcpy(in1, (const void *)(uintptr_t)src1, 16);
                    for (int i = 0; i < 16; i++) out1[i] = (v0[i] < 16) ? in1[v0[i]] : 0;
                    uint64_t dst1 = LD64(x10 + ((uint64_t)LD16(x14 + x13 + 2ull) << 3));
                    memcpy((void *)(uintptr_t)dst1, out1, 16);

                    x14 += 4ull;
                    uint64_t src2 = LD64(x10 + ((uint64_t)LD16(x14) << 3));
                    uint8_t in2[16], out2[16];
                    memcpy(in2, (const void *)(uintptr_t)src2, 16);
                    for (int i = 0; i < 16; i++) out2[i] = (v0[i] < 16) ? in2[v0[i]] : 0;
                    uint64_t dst2 = LD64(x10 + ((uint64_t)LD16(x14 + x13) << 3));
                    memcpy((void *)(uintptr_t)dst2, out2, 16);
                    memcpy(&c->v[1], out2, 16);
                } while (x12 != x11);
                c->x[11] = x11; c->x[12] = x12; c->x[13] = x13; c->x[14] = x14;
                pc = 0x71046a1618ull;
            }
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71046a207cull) {
        uint64_t d8 = LD64(c->sp + 0x70ull);
        memcpy(&c->v[8], &d8, 8);
        c->x[20] = LD64(c->sp + 0xd0ull); c->x[19] = LD64(c->sp + 0xd8ull);
        c->x[22] = LD64(c->sp + 0xc0ull); c->x[21] = LD64(c->sp + 0xc8ull);
        c->x[24] = LD64(c->sp + 0xb0ull); c->x[23] = LD64(c->sp + 0xb8ull);
        c->x[26] = LD64(c->sp + 0xa0ull); c->x[25] = LD64(c->sp + 0xa8ull);
        c->x[28] = LD64(c->sp + 0x90ull); c->x[27] = LD64(c->sp + 0x98ull);
        c->x[29] = LD64(c->sp + 0x80ull); c->x[30] = LD64(c->sp + 0x88ull);
        c->sp += 0xe0ull;
        return;
    }
    if (!fn && (pc == 0x71046a00d4ull || pc == 0x71046a0108ull || pc == 0x71046a013cull ||
                pc == 0x71046a0184ull || pc == 0x71046a01bcull || pc == 0x71046a0200ull)) {
        uint64_t x8 = LD64(c->x[26]);
        uint16_t i0 = LD16(c->x[21]), i1 = LD16(c->x[21] + 2ull);
        uint16_t i2 = LD16(c->x[21] + 4ull), i3 = LD16(c->x[21] + 6ull);
        uint16_t i4 = LD16(c->x[21] + 8ull);
        uint64_t p0 = LD64(x8 + ((uint64_t)i0 << 3));
        uint64_t p1 = LD64(x8 + ((uint64_t)i1 << 3));
        uint64_t p2 = LD64(x8 + ((uint64_t)i2 << 3));
        uint64_t p3 = LD64(x8 + ((uint64_t)i3 << 3));
        uint64_t p4 = LD64(x8 + ((uint64_t)i4 << 3));
        uint32_t out[4];
        for (int k = 0; k < 4; k++) {
            uint32_t u0 = LD32(p0 + (uint64_t)k * 4), u1 = LD32(p1 + (uint64_t)k * 4);
            uint32_t u2 = LD32(p2 + (uint64_t)k * 4), u3 = LD32(p3 + (uint64_t)k * 4);
            float f0, f1; memcpy(&f0, &u0, 4); memcpy(&f1, &u1, 4);
            int cond = 0;
            if (pc == 0x71046a00d4ull)      cond = (f1 > f0);
            else if (pc == 0x71046a0108ull) cond = (f1 >= f0);
            else if (pc == 0x71046a013cull) cond = (f0 == f1);
            else if (pc == 0x71046a0184ull) cond = ((int32_t)u1 > (int32_t)u0);
            else if (pc == 0x71046a01bcull) cond = ((int32_t)u0 > (int32_t)u1);
            else                            cond = ((int32_t)u0 == (int32_t)u1);
            if (pc == 0x71046a01bcull) out[k] = cond ? u3 : u2;
            else                       out[k] = cond ? u2 : u3;
        }
        memcpy(&c->v[0], out, 16);
        c->x[8] = p4;
        pc = (pc == 0x71046a01bcull) ? 0x71046a1290ull : 0x71046a1294ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7106b8f94cull || pc == 0x7106b8f960ull || pc == 0x7106b8f974ull ||
                pc == 0x7106b8f998ull || pc == 0x7106b8f9acull || pc == 0x7106b8f9bcull ||
                pc == 0x7106b8f9d4ull)) {
        if (pc == 0x7106b8f94cull) {
            c->x[8] = LD64(c->x[23]); ST64(c->x[29] + 0x248ull, c->x[8]);
        } else if (pc == 0x7106b8f960ull) {
            c->x[8] = LD64(c->x[23]); ST64(c->x[29] + 0x250ull, c->x[8]);
        } else if (pc == 0x7106b8f974ull) {
            c->x[0] = LD64(c->x[23]); c->x[1] = LD64(c->x[29] + 0x1e8ull);
            c->pc = 0x7106b36e30ull; c->x[30] = 0x7106b8f980ull; rt_dispatch(c);
            c->x[4] = 0x71076c1128ull;
            ST64(c->x[29] + 0x258ull, c->x[0]);
        } else if (pc == 0x7106b8f998ull) {
            c->x[8] = LD64(c->x[23]); ST64(c->x[23] + 8ull, c->x[8]);
        } else if (pc == 0x7106b8f9acull) {
            ST64(c->x[29] + 0x40ull, 0ull);
        } else if (pc == 0x7106b8f9bcull) {
            uint64_t lo = LD64(c->x[23]), hi = LD64(c->x[23] + 8ull);
            ST64(c->x[23], hi); ST64(c->x[23] + 8ull, lo);
        } else {
            c->x[8] = LD64(c->x[29] + 0x20ull); ST64(c->x[23], c->x[8]);
        }
        uint32_t w0 = LD32(c->x[29] + 0x18ull);
        c->x[0] = w0;
        pc = (w0 != 0) ? 0x7106b90b2cull : 0x7106b92264ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x7102f24a9cull || pc == 0x7102f24ad8ull || pc == 0x7102f24b14ull)) {
        uint64_t helper = (pc == 0x7102f24a9cull) ? 0x7102f32edcull :
                          (pc == 0x7102f24ad8ull) ? 0x7102f3333cull : 0x7102f3379cull;
        uint64_t str_arg = (pc == 0x7102f24a9cull) ? 0x7109bbafa8ull :
                           (pc == 0x7102f24ad8ull) ? 0x7109bbb0f8ull : 0x7109bbb248ull;
        c->pc = helper; c->x[30] = pc + 4ull; rt_dispatch(c);
        c->x[1] = str_arg; c->x[0] = c->x[19]; c->x[2] = 0ull;
        c->pc = 0x71024bcf70ull; c->x[30] = pc + 0x18ull; rt_dispatch(c);
        c->x[19] = c->x[0]; c->x[20] = c->x[1];
        c->pc = helper; c->x[30] = pc + 0x24ull; rt_dispatch(c);
        c->x[0] = c->x[19]; c->x[1] = c->x[20];
        c->x[20] = LD64(c->sp + 0x20ull); c->x[19] = LD64(c->sp + 0x28ull);
        c->x[29] = LD64(c->sp + 0x10ull); c->x[30] = LD64(c->sp + 0x18ull);
        c->sp += 0x30ull;
        return;
    }
    if (!fn && pc == 0x71046a00acull) {
        uint64_t x8 = LD64(c->x[26]);
        uint16_t i0 = LD16(c->x[21]), i1 = LD16(c->x[21] + 2ull);
        uint64_t p0 = LD64(x8 + ((uint64_t)i0 << 3));
        uint64_t p1 = LD64(x8 + ((uint64_t)i1 << 3));
        uint32_t out[4];
        for (int k = 0; k < 4; k++) {
            out[k] = LD32(p0 + (uint64_t)k * 4) + LD32(0x71072f1140ull + (uint64_t)k * 4);
        }
        memcpy(&c->v[0], out, 16);
        c->x[8] = p1;
        pc = 0x710469fbacull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71046a0bb4ull) {
        uint64_t x8 = LD64(c->x[26]);
        uint16_t i0 = LD16(c->x[21]), i1 = LD16(c->x[21] + 2ull);
        uint64_t p0 = LD64(x8 + ((uint64_t)i0 << 3));
        uint64_t p1 = LD64(x8 + ((uint64_t)i1 << 3));
        int32_t out[4];
        const float eps = 1e-8f; /* 0x322bcc77 */
        for (int k = 0; k < 4; k++) {
            uint32_t u0 = LD32(p0 + (uint64_t)k * 4), u1 = LD32(p1 + (uint64_t)k * 4);
            float f0, f1; memcpy(&f0, &u0, 4); memcpy(&f1, &u1, 4);
            if (fabsf(f1) > eps) {
                float q = f0 / f1;
                out[k] = (int32_t)q;
            } else {
                out[k] = 0;
            }
        }
        memcpy(&c->v[0], out, 16);
        c->x[8] = x8; c->x[10] = p1;
        pc = 0x71046a16bcull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710469f8c4ull || pc == 0x710469f8f0ull ||
                pc == 0x710469f9f8ull || pc == 0x710469fa24ull ||
                pc == 0x710469fa50ull || pc == 0x710469fa7cull ||
                pc == 0x710469faa8ull || pc == 0x710469fad4ull ||
                pc == 0x710469f91cull || pc == 0x710469f93cull || pc == 0x710469f95cull)) {
        uint64_t x8 = LD64(c->x[26]);
        uint16_t i0 = LD16(c->x[21]), i1 = LD16(c->x[21] + 2ull);
        uint64_t p0 = LD64(x8 + ((uint64_t)i0 << 3));
        uint64_t p1 = LD64(x8 + ((uint64_t)i1 << 3));
        int32_t out[4];
        if (pc == 0x710469f8c4ull || pc == 0x710469f8f0ull ||
            pc == 0x710469f9f8ull || pc == 0x710469fa24ull ||
            pc == 0x710469fa50ull || pc == 0x710469fa7cull ||
            pc == 0x710469faa8ull || pc == 0x710469fad4ull) {
            uint16_t i2 = LD16(c->x[21] + 4ull);
            uint64_t p2 = LD64(x8 + ((uint64_t)i2 << 3));
            for (int k = 0; k < 4; k++) {
                int32_t a = (int32_t)LD32(p0 + (uint64_t)k * 4);
                int32_t b = (int32_t)LD32(p1 + (uint64_t)k * 4);
                if (pc == 0x710469f8c4ull)      out[k] = (a < b ? a : b);
                else if (pc == 0x710469f8f0ull) out[k] = (a > b ? a : b);
                else if (pc == 0x710469f9f8ull) out[k] = (b > a) ? -1 : 0;
                else if (pc == 0x710469fa24ull) out[k] = (b >= a) ? -1 : 0;
                else if (pc == 0x710469fa50ull) out[k] = (a > b) ? -1 : 0;
                else if (pc == 0x710469fa7cull) out[k] = (a >= b) ? -1 : 0;
                else if (pc == 0x710469faa8ull) out[k] = (a == b) ? -1 : 0;
                else                            out[k] = (a != b) ? -1 : 0;
            }
            c->x[8] = p2;
            pc = 0x71046a16c4ull;
        } else {
            for (int k = 0; k < 4; k++) {
                int32_t a = (int32_t)LD32(p0 + (uint64_t)k * 4);
                if (pc == 0x710469f91cull)      out[k] = (a < 0) ? -a : a;
                else if (pc == 0x710469f93cull) out[k] = -a;
                else                            out[k] = (a < 0) ? -1 : 1;
            }
            c->x[8] = p1;
            pc = 0x710469fbacull;
        }
        memcpy(&c->v[0], out, 16);
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x71046a0d9cull || pc == 0x71046a0dc4ull)) {
        uint64_t x8 = LD64(c->x[26]);
        uint16_t i0 = LD16(c->x[21]), i1 = LD16(c->x[21] + 2ull);
        uint64_t p0 = LD64(x8 + ((uint64_t)i0 << 3));
        uint64_t p1 = LD64(x8 + ((uint64_t)i1 << 3));
        if (pc == 0x71046a0d9cull) {
            float out[4];
            for (int k = 0; k < 4; k++) {
                int32_t a = (int32_t)LD32(p0 + (uint64_t)k * 4);
                uint32_t u1 = LD32(p1 + (uint64_t)k * 4);
                float f1; memcpy(&f1, &u1, 4);
                out[k] = f1 * (float)a;
            }
            memcpy(&c->v[0], out, 16);
            c->x[8] = x8; c->x[10] = p1;
            pc = 0x71046a16bcull;
        } else {
            uint16_t i2 = LD16(c->x[21] + 4ull), i3 = LD16(c->x[21] + 6ull);
            uint64_t p2 = LD64(x8 + ((uint64_t)i2 << 3));
            uint64_t p3 = LD64(x8 + ((uint64_t)i3 << 3));
            float out[4];
            for (int k = 0; k < 4; k++) {
                int32_t a = (int32_t)LD32(p0 + (uint64_t)k * 4);
                uint32_t u1 = LD32(p1 + (uint64_t)k * 4);
                uint32_t u2 = LD32(p2 + (uint64_t)k * 4);
                float f1, f2; memcpy(&f1, &u1, 4); memcpy(&f2, &u2, 4);
                out[k] = f2 + f1 * (float)a;
            }
            memcpy((void *)(uintptr_t)p3, out, 16);
            memcpy(&c->v[2], out, 16);
            c->x[21] += 9ull;
            c->x[8] = p3;
            pc = 0x710469ebd8ull;
        }
        fn = dispatch_lookup(pc);
    }
    if (!fn && pc == 0x71046a6e2cull) {
        uint64_t x12 = LD64(c->sp + 8ull);
        uint64_t x11 = LD64(x12 + 24ull);
        x12 = LD64(x12 + 16ull);
        uint64_t x10 = x11 + (uint64_t)(uint32_t)c->x[8] * 0x78ull;
        uint32_t w9 = (uint32_t)c->x[9] >> 2;
        uint64_t x11_arr = LD64(x12 + 0x20ull) + (c->x[8] << 2);
        uint32_t w10 = LD32(x10 + 0x3cull);
        uint32_t old = __atomic_fetch_add((uint32_t *)(uintptr_t)x11_arr, w9, __ATOMIC_SEQ_CST);
        uint64_t off8 = c->x[8] << 2;
        ST32(LD64(c->x[20] + 8ull) + off8, old + w10);
        uint64_t x10_b = LD64(c->x[20] + 0x10ull);
        ST32(x10_b + off8, LD32(x10_b + off8) + w9);
        c->x[22] += 4ull;
        c->x[8] = off8;
        c->x[9] = LD32(x10_b + off8);
        c->x[10] = x10_b;
        c->x[11] = LD32(x10_b + off8) - w9;
        c->x[12] = old;
        c->x[13] = old + w9;
        c->x[14] = 0;
        pc = 0x71046a2130ull;
        fn = dispatch_lookup(pc);
    }
    if (!fn && (pc == 0x710256bd9cull || pc == 0x710256bda8ull || pc == 0x710256bdb4ull)) {
        uint64_t o1 = (pc == 0x710256bd9cull) ? 0x60ull : (pc == 0x710256bda8ull) ? 0x58ull : 0x50ull;
        uint64_t o2 = (pc == 0x710256bd9cull) ? 0x28ull : (pc == 0x710256bda8ull) ? 0x20ull : 0x18ull;
        ST64(c->x[20] + o1, c->x[24]);
        ST64(c->x[20] + o2, c->x[26]);
        ST64(c->x[20] + 0x78ull, c->x[23]);
        ST32(c->x[19], 1u);
        ST32(c->x[19] + 4ull, 2u);
        c->x[20] = LD64(c->sp + 0x50ull); c->x[19] = LD64(c->sp + 0x58ull);
        c->x[22] = LD64(c->sp + 0x40ull); c->x[21] = LD64(c->sp + 0x48ull);
        c->x[27] = LD64(c->sp + 0x10ull);
        c->x[24] = LD64(c->sp + 0x30ull); c->x[23] = LD64(c->sp + 0x38ull);
        c->x[26] = LD64(c->sp + 0x20ull); c->x[25] = LD64(c->sp + 0x28ull);
        c->x[29] = LD64(c->sp + 0x0ull);  c->x[30] = LD64(c->sp + 0x8ull);
        c->sp += 0x60ull;
        return;
    }
    if (!fn && niagara_vm_dispatch(c, pc)) {
        return;
    }
    if (!fn) {
        uint64_t off = 0;
        const char *sym = loader_symbol_at(pc, &off);
        FATAL("rt_dispatch: unknown target 0x%llx (%s+0x%llx) lr=0x%llx\n",
              (unsigned long long)pc, sym ? sym : "?", (unsigned long long)off,
              (unsigned long long)c->x[30]);
    }
    if (pc == 0x7101472d10ull) {
        extern volatile int g_ue4ss_hook_active;
        if (g_ue4ss_hook_active) {
            extern int ue4ss_on_process_event(Cpu *c, GuestFn orig_fn);
            if (ue4ss_on_process_event(c, fn)) return;
        }
    }
    {
        extern volatile int g_ue4ss_native_hook_count;
        if (__builtin_expect(g_ue4ss_native_hook_count > 0, 0)) {
            extern int ue4ss_on_native_hook(Cpu *c, uint64_t pc, GuestFn orig_fn);
            if (ue4ss_on_native_hook(c, pc, fn)) return;
        }
    }
    fn(c);
}

extern int echo_menu_render_scale(void);
extern int echo_menu_encounter_rate(void);
extern bool echo_menu_cursor_memory(void);
extern int echo_menu_exp_rate(void);
extern int echo_menu_gil_rate(void);
extern int echo_menu_vision_xp_rate(void);

typedef struct {
    uint64_t k0;
    uint64_t k1;
    uint32_t idx;
    uint8_t used;
} CursorCacheEntry;

#define CURSOR_CACHE_CAP 512
static CursorCacheEntry g_cursor_cache[CURSOR_CACHE_CAP];

static inline uint64_t cursor_key_norm1(uint64_t k1) {
    // Match FindListFirstIndex comparison: byte 0 (bUseItem) and upper 32 bits (CommandId).
    return (k1 & 0xffffffff000000ffull);
}

static void cursor_cache_put(uint64_t k0, uint64_t k1, uint32_t idx) {
    if ((int32_t)k0 < 0) return;
    uint64_t nk1 = cursor_key_norm1(k1);
    uint32_t slot = (uint32_t)((k0 * 0x9e3779b97f4a7c15ull) ^ (nk1 * 0xbf58476d1ce4e5b9ull)) & (CURSOR_CACHE_CAP - 1);
    for (uint32_t i = 0; i < CURSOR_CACHE_CAP; i++) {
        CursorCacheEntry *e = &g_cursor_cache[(slot + i) & (CURSOR_CACHE_CAP - 1)];
        if (!e->used || (e->k0 == k0 && e->k1 == nk1)) {
            e->k0 = k0;
            e->k1 = nk1;
            e->idx = idx;
            e->used = 1;
            return;
        }
    }
}

static bool cursor_cache_get(uint64_t k0, uint64_t k1, uint32_t *out_idx) {
    uint64_t nk1 = cursor_key_norm1(k1);
    uint32_t slot = (uint32_t)((k0 * 0x9e3779b97f4a7c15ull) ^ (nk1 * 0xbf58476d1ce4e5b9ull)) & (CURSOR_CACHE_CAP - 1);
    for (uint32_t i = 0; i < CURSOR_CACHE_CAP; i++) {
        CursorCacheEntry *e = &g_cursor_cache[(slot + i) & (CURSOR_CACHE_CAP - 1)];
        if (!e->used) return false;
        if (e->k0 == k0 && e->k1 == nk1) {
            *out_idx = e->idx;
            return true;
        }
    }
    return false;
}

int rt_hook(Cpu *c, uint64_t site) {
    switch (site) {
    case 0x710529bd0cull:   // GetCurDifficultyExpRate return (fmov s0, s8)
    case 0x710529bda0ull:   // GetCurDifficultyMoneyRate return (fmov s0, s8)
    case 0x710529be34ull: { // GetCurDifficultyMRPointRate return (fmov s0, s8)
        const char *env_name = (site == 0x710529bd0cull) ? "ECHO_EXP_RATE"
                             : (site == 0x710529bda0ull) ? "ECHO_GIL_RATE"
                                                         : "ECHO_VISION_XP_RATE";
        int rate = 100;
        const char *env = getenv(env_name);
        if (env && env[0]) {
            rate = atoi(env);
        } else {
            rate = (site == 0x710529bd0cull) ? echo_menu_exp_rate()
                 : (site == 0x710529bda0ull) ? echo_menu_gil_rate()
                                             : echo_menu_vision_xp_rate();
        }
        if (rate < 0) rate = 0;
        if (rate > 300) rate = 300;
        if (rate == 100) return 0;
        float base = 0.0f;
        uint32_t bits = (uint32_t)c->v[8];
        memcpy(&base, &bits, sizeof(base));
        base *= (float)rate / 100.0f;
        memcpy(&bits, &base, sizeof(bits));
        c->v[0] = (u128)bits;
        return 1;
    }
    case 0x71052e1994ull: // Save (unitId, depth, bUseItem, CommandId) -> index on command decide
    case 0x71052e1a60ull: { // Save (unitId, depth, bUseItem, CommandId) -> index in AddListFirstIndex
        uint32_t idx = 0;
        memcpy(&idx, (const void *)(uintptr_t)(c->x[29] + 0x1cull), sizeof(idx));
        cursor_cache_put(c->x[0], c->x[1], idx);
        return 0;
    }
    case 0x71052e1d8cull: { // FindListFirstIndex gate: restore from cross-battle cache or bypass 0x198/0x19a check
        int enabled = 0;
        const char *env = getenv("ECHO_CURSOR_MEMORY");
        if (env && env[0]) {
            enabled = atoi(env) != 0;
        } else {
            enabled = echo_menu_cursor_memory() ? 1 : 0;
        }
        if (!enabled) return 0;
        uint32_t idx = 0;
        if (c->x[3] && cursor_cache_get(c->x[1], c->x[2], &idx)) {
            memcpy((void *)(uintptr_t)c->x[3], &idx, sizeof(idx));
            c->x[0] = 1u;
            return 2; // jump to L_71052e1f74 (return true)
        }
        return 1;
    }
    case 0x71051ba56cull: { // Random encounter movement distance decrement
        int rate = 100;
        const char *env = getenv("ECHO_ENCOUNTER_RATE");
        if (env && env[0]) {
            rate = atoi(env);
        } else {
            rate = echo_menu_encounter_rate();
        }
        if (rate < 0) rate = 0;
        if (rate > 300) rate = 300;
        if (rate != 100) {
            float dec = 0.0f;
            uint32_t bits = (uint32_t)c->v[0];
            memcpy(&dec, &bits, sizeof(dec));
            dec *= (float)rate / 100.0f;
            memcpy(&bits, &dec, sizeof(bits));
            c->v[0] = (u128)bits;
        }
        return 0;
    }
    case 0x71052d3e0cull:  // r.DynamicRes.MinScreenPercentage %f
    case 0x71052d3ea0ull:  // r.DynamicRes.MinScreenPercentage %f
    case 0x71052d3f34ull:  // r.DynamicRes.MaxScreenPercentage %f
    case 0x71052d3fc8ull:  // r.DynamicRes.MaxScreenPercentage %f
    case 0x710514301cull:  // r.ScreenPercentage %.1f
    case 0x71051430e4ull: { // r.ScreenPercentage %.1f
        int scale = 0;
        const char *env = getenv("ECHO_RENDER_SCALE");
        if (env && env[0]) {
            scale = atoi(env);
        } else {
            scale = echo_menu_render_scale();
        }
        if (scale >= 50 && scale <= 250) {
            double val = (double)scale;
            uint64_t bits = 0;
            memcpy(&bits, &val, sizeof(bits));
            c->v[0] = (u128)bits;
        }
        return 0;
    }
    default:
        break;
    }
    (void)c; (void)site;
    return 0;
}

void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    FATAL("unhandled svc #0x%x at 0x%llx\n", imm, (unsigned long long)pc);
}

void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) {
    (void)c;
    FATAL("guest brk #0x%x at 0x%llx\n", imm, (unsigned long long)pc);
}

void rt_udf(Cpu *c, uint64_t pc) {
    (void)c;
    FATAL("guest udf/trap at 0x%llx\n", (unsigned long long)pc);
}

uint64_t rt_ticks(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    // Switch cntpct_el0 runs at 19.2 MHz
    return (uint64_t)ts.tv_sec * 19200000ull + ((uint64_t)ts.tv_nsec * 192ull) / 10000ull;
}
