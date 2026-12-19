#pragma once
// C++20 AAPCS64 thunk generator: automatically wraps any C/C++ NVN function into a Cpu* HostFn.
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

extern "C" {
#include "cpu.h"
uint64_t hle_register(const char *name, void (*fn)(Cpu *c));
}

namespace nvn {

struct AbiCursor {
    int gpr = 0;
    int fpr = 0;
    int stk = 0;

    uint64_t next_gpr(const Cpu *c) {
        if (gpr < 8) return c->x[gpr++];
        uint64_t v = LD64(c->sp + (uint64_t)stk * 8ull);
        stk++;
        return v;
    }

    template <typename T>
    T next_fpr(const Cpu *c) {
        if (fpr < 8) {
            T v;
            std::memcpy(&v, &c->v[fpr++], sizeof(T));
            return v;
        }
        T v;
        uint64_t raw = LD64(c->sp + (uint64_t)stk * 8ull);
        stk++;
        std::memcpy(&v, &raw, sizeof(T));
        return v;
    }
};

template <typename T>
inline T read_arg(const Cpu *c, AbiCursor &cur) {
    if constexpr (std::is_floating_point_v<T>) {
        return cur.next_fpr<T>(c);
    } else if constexpr (std::is_pointer_v<T>) {
        return reinterpret_cast<T>(static_cast<uintptr_t>(cur.next_gpr(c)));
    } else {
        return static_cast<T>(cur.next_gpr(c));
    }
}

template <typename R>
inline void write_ret(Cpu *c, R val) {
    if constexpr (std::is_floating_point_v<R>) {
        c->v[0] = 0;
        std::memcpy(&c->v[0], &val, sizeof(R));
    } else if constexpr (std::is_pointer_v<R>) {
        c->x[0] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(val));
    } else {
        c->x[0] = static_cast<uint64_t>(val);
    }
}

template <typename FnPtr, FnPtr Fn, typename R, typename... Args, size_t... Is>
inline void invoke_impl(Cpu *c, std::index_sequence<Is...>) {
    AbiCursor cur;
    // Note: C++ parameter evaluation order in function calls is unspecified, so unpack into a tuple left-to-right!
    auto args = std::tuple<std::decay_t<Args>...>{read_arg<std::decay_t<Args>>(c, cur)...};
    if constexpr (std::is_void_v<R>) {
        Fn(std::get<Is>(args)...);
    } else {
        R r = Fn(std::get<Is>(args)...);
        write_ret<R>(c, r);
    }
}

template <typename FnPtr, FnPtr Fn>
struct ThunkHelper;

template <typename R, typename... Args, R (*Fn)(Args...)>
struct ThunkHelper<R (*)(Args...), Fn> {
    static void call(Cpu *c) {
        invoke_impl<R (*)(Args...), Fn, R, Args...>(c, std::index_sequence_for<Args...>{});
    }
};

template <typename FnPtr, FnPtr Fn>
void abi_thunk(Cpu *c) {
    ThunkHelper<FnPtr, Fn>::call(c);
}

}  // namespace nvn
