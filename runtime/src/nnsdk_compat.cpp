#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "nnsdk/host.h"
#include "nnsdk/os.h"
#include "nnsdk/runtime.h"
#include "nnsdk/watch.h"

extern "C" {
extern const char *g_game_dir;
uint64_t rt_ticks(void);
}

namespace nnsdk {

const NnsdkHost& host() {
    static NnsdkHost h = [] {
        NnsdkHost x{};
        x.make_stub = [](const char*, uint64_t) -> void* { return nullptr; };
        return x;
    }();
    return h;
}

void on_thread_start() {}
void run_thread_atexit() {}

std::string fs_host_path(const char* path) {
    if (!path) return {};
    const char* colon = std::strchr(path, ':');
    const char* rel = colon ? colon + 1 : path;
    while (*rel == '/') rel++;
    std::string base = g_game_dir ? g_game_dir : "../game";
    if (colon && std::strncmp(path, "rom", 3) == 0) return base + "/romfs/" + rel;
    return std::string("./saves/") + rel;
}

bool tv_mode() { return true; }
void frame_queued() {}
void frame_presented() {}

bool alias_heap_pages(void* dst, const void* src, size_t size) {
    if (dst && src && size) std::memcpy(dst, src, size);
    return true;
}

void signal_system_event(nn::os::SystemEventType*) {}
bool signal_system_event_if_alive(nn::os::SystemEventType*) { return false; }
bool clear_system_event_if_alive(nn::os::SystemEventType*) { return false; }
void create_system_event(nn::os::SystemEventType*, bool, bool) {}

namespace watch {
void init_heap(uintptr_t, size_t) {}
void heap_changed(uintptr_t, size_t) {}
void heap_forget(uintptr_t, size_t) {}
void add_virtual_range(uintptr_t, size_t) {}
void virtual_mapped(uintptr_t, size_t, uintptr_t) {}
void before_kernel_write(void*, size_t) {}
bool watchable(uintptr_t, size_t) { return false; }
void collect(uintptr_t, size_t, std::vector<uint64_t>&, std::vector<std::pair<size_t, size_t>>*) {}
bool fully_mapped(uintptr_t, size_t) { return true; }
uint64_t faults() { return 0; }
uint64_t protects() { return 0; }
uint64_t protect_ns() { return 0; }
}  // namespace watch

}  // namespace nnsdk

namespace nn::os {
uint64_t GetSystemTick() { return rt_ticks(); }
void SignalEvent(EventType*) {}
void ClearEvent(EventType*) {}
void LockMutex(MutexType*) {}
void UnlockMutex(MutexType*) {}
bool TryLockMutex(MutexType*) { return true; }
void FinalizeMutex(MutexType*) {}
}  // namespace nn::os

namespace nvn {
void pin_background_thread() {}
void pin_critical_thread() {}
void refresh_critical_threads() {}
}  // namespace nvn
