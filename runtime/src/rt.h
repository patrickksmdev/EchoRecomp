#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "cpu.h"

static inline void __attribute__((format(printf, 1, 2))) rt_log(const char *fmt, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof b) {
        fwrite(b, 1, (size_t)n, stderr);
        return;
    }
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

#define LOG(...) rt_log(__VA_ARGS__)
#define FATAL(...) do { rt_log("FATAL: " __VA_ARGS__); abort(); } while (0)

// Guest address space layout (1:1 guest == host on Linux x86-64)
#define GUEST_LO          0x7100000000ull
#define GUEST_SIZE        0x0200000000ull  // 8 GB window
#define SUBSDK0_BASE      (GUEST_LO + 0x0000000000ull)
#define MAIN_BASE         (GUEST_LO + 0x0001000000ull)
#define HLE_BASE          (GUEST_LO + 0x0020000000ull)
#define HLE_SIZE          0x0000100000ull
#define TLS_BASE          (GUEST_LO + 0x0021000000ull)
#define TLS_SIZE          0x0000100000ull
#define HLE_HEAP          (GUEST_LO + 0x0022000000ull)
#define HLE_HEAP_SIZE     0x0010000000ull
#define GUEST_STACK_BASE  (GUEST_LO + 0x0040000000ull)
#define GUEST_STACK_SIZE  0x0010000000ull  // 256 MB for thread stacks
#define HEAP_BASE         (GUEST_LO + 0x0060000000ull)
#define HEAP_MAX          0x0100000000ull  // 4 GB guest heap

typedef struct Module {
    const char *name;
    uint64_t base, size;
    uint64_t text_off, text_size, ro_off, ro_size, data_off, data_size;
    uint64_t dynamic, init, fini, init_array, init_array_sz, fini_array, fini_array_sz;
    uint64_t symtab, strtab, nsyms;
} Module;

extern Module g_modules[4];
extern int g_nmodules;
extern const char *g_game_dir;

void plat_reserve_guest(void);
void plat_commit(uint64_t addr, uint64_t size);

void loader_load(const char *exefs_dir);
uint64_t loader_find_symbol(const char *name);
const char *loader_symbol_at(uint64_t addr, uint64_t *offset);

typedef void (*HostFn)(Cpu *c);
void dispatch_init(void);
void dispatch_add_table(const uint64_t *addrs, const GuestFn *fns, uint64_t count);
GuestFn dispatch_lookup(uint64_t addr);
uint64_t hle_register(const char *name, HostFn fn);
HostFn hle_lookup_impl(const char *name);
const char *hle_name_at(uint64_t pc);
