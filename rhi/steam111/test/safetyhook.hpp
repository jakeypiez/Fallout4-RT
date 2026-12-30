#pragma once
// Stands in for SafetyHook in hooks_test: takes down where a hook would go and changes nothing.
#include <stdint.h>
#include <vector>
extern std::vector<uintptr_t> g_testHooks;
namespace safetyhook {
union Xmm { uint8_t u8[16]; uint16_t u16[8]; uint32_t u32[4]; uint64_t u64[2]; float f32[4]; double f64[2]; };
struct Context { Xmm xmm0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7, xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15; uintptr_t rflags, r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rdx, rcx, rbx, rax, rbp, rsp, trampoline_rsp, rip; };
using MidHookFn = void (*)(Context&);
struct MidHook { bool on = false; bool enabled() const { return on; } };
struct InlineHook {
    bool on = false; bool enabled() const { return on; } explicit operator bool() const { return on; }
    template <typename R = void, typename... A> R call(A...) const { return R(); }
    template <typename R = void, typename... A> R stdcall(A...) const { return R(); }
    template <typename R = void, typename... A> R fastcall(A...) const { return R(); }
    template <typename R = void, typename... A> R unsafe_call(A...) const { return R(); }
    template <typename T> T original() const { return T(); }
};
template <typename T> MidHook create_mid(T at, MidHookFn) { g_testHooks.push_back((uintptr_t)at); MidHook h; h.on = true; return h; }
template <typename T, typename D> InlineHook create_inline(T at, D) { g_testHooks.push_back((uintptr_t)at); InlineHook h; h.on = true; return h; }
}
