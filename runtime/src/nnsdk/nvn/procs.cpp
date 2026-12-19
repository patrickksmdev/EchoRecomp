#include <cstring>
#include <string>

#include "nnsdk/nvn/nvn.h"
#include "nnsdk/runtime.h"

namespace {

std::mutex& procs_mutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<std::string, void*>& implemented() {
    static std::unordered_map<std::string, void*> map;
    return map;
}

std::unordered_map<std::string, void*>& resolved() {
    static std::unordered_map<std::string, void*> map;
    return map;
}

}  // namespace

void nvn::register_proc(const char* name, void* fn) {
    std::lock_guard lock(procs_mutex());
    implemented()[name] = fn;
}

void* nvn::find_proc(const char* name) {
    if (!name) return nullptr;
    std::lock_guard lock(procs_mutex());
    auto& cache = resolved();
    if (auto it = cache.find(name); it != cache.end()) return it->second;
    auto it = implemented().find(name);
    auto thunk = it != implemented().end() ? reinterpret_cast<void (*)(Cpu *)>(it->second) : nullptr;
    void* guest_fn = reinterpret_cast<void*>(static_cast<uintptr_t>(hle_register(name, thunk)));
    cache.emplace(name, guest_fn);
    return guest_fn;
}

extern "C" void* nvnDeviceGetProcAddress(const void*, const char* name) { return name ? nvn::find_proc(name) : nullptr; }
NVN_PROC(nvnDeviceGetProcAddress);

extern "C" void* nvnBootstrapLoader(const char* name) {
    NVN_LOG("bootstrap: %s\n", name ? name : "(null)");
    return nvn::find_proc(name);
}
NVN_PROC(nvnBootstrapLoader);

namespace {
void nvnLoadCProcs(void*, void*) {}
}  // namespace
NVN_PROC(nvnLoadCProcs);
