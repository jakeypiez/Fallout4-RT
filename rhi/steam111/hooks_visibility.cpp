// Fallout 4 Steam 1.11.240.0. The engine owns construction, work lists and
// destruction. Keep the allocation count, job arguments and merge in sync.
#include "f4rt_common.h"
#include <atomic>

namespace {
using UmbraFn = int (__cdecl*)(int, int);
UmbraFn query = nullptr;
enum { WantJobs=1, Launch=2, Jobs=3, SkipShadow=7 };
constexpr size_t stride=0x19220;
constexpr unsigned original=4;
unsigned requested = original;
std::atomic<bool> enabled{false};
std::atomic<unsigned> samples{0};

// The 1.11 destructor reads the array's element count and releases every
// element and its buffers. Allocate once with that same array header.
void Allocate(safetyhook::Context& c) {
    if (!enabled) return;
    c.rdx = 8 + requested * stride;
    c.rip = g_exe + 0x021B1391;
}
void Construct(safetyhook::Context& c) {
    if (!enabled) return;
    *reinterpret_cast<uint64_t*>(c.r14 - 8) = requested;
    c.rbp = requested;
    c.rip = g_exe + 0x021B13B2;
}
void InitIndexes(safetyhook::Context& c) {
    if (!enabled) return;
    for (unsigned i=original; i<requested; ++i)
        *reinterpret_cast<unsigned*>(c.r14 + i * stride + 0x19214) = i;
}
void Start(safetyhook::Context& c, uintptr_t next) {
    if (!enabled) return;
    auto slots = *reinterpret_cast<const uintptr_t*>(c.rsi + 0x108);
    const auto count = slots ? *reinterpret_cast<const uint64_t*>(slots - 8) : 0;
    const unsigned n = count == requested ? requested : original;
    auto list = *reinterpret_cast<const uintptr_t*>(c.rsi + 0x48);
    auto local = list ? *reinterpret_cast<const uintptr_t*>(list) : 0;
    unsigned threads = 0;
    if (local) {
        auto& limit = *reinterpret_cast<unsigned*>(local + 0xc4);
        if (limit == original && n > original) limit = n < 6 ? n : 6;
        threads = limit;
    }
    query(Launch, n);
    if (samples.load(std::memory_order_relaxed) == 0 && samples.fetch_add(1)==0 && g_log)
        g_log("Visibility: %u tiles, %u worker threads, %llu allocated slots", n, threads,
            static_cast<unsigned long long>(count));
    c.r12 = static_cast<uint32_t>(c.r14);
    c.r13 = n;
    c.rip = g_exe + next;
}
void Single(safetyhook::Context& c) { Start(c, 0x021B1CB2); }
void Multi(safetyhook::Context& c) { Start(c, 0x021B1E19); }
unsigned ActiveTiles() {
    return query(Jobs,0)==static_cast<int>(requested) ? requested : original;
}
void Worker(safetyhook::Context& c) {
    if (!enabled) return;
    *reinterpret_cast<unsigned*>(c.rsp + 0x40) = ActiveTiles();
    c.rip = g_exe + 0x021B3C0A;
}
void Merge(safetyhook::Context& c) {
    if (!enabled) return;
    c.r14 = ActiveTiles() - 1;
    c.rip = g_exe + 0x021B2192;
}
void Shadow(safetyhook::Context& c) {
    // The rain test and normal view query are independent of this flag.
    if (*reinterpret_cast<const uint8_t*>(c.rbp + 0x2c0) && query(SkipShadow,0)) {
        c.rdi = 0;
        c.rip = g_exe + 0x021B2410;
    }
}
}

void InstallVisibilityHooks() {
    query = ResolveRhi<UmbraFn>("F4RHI_Umbra");
    if (!query) return;
    const uint8_t shadow[] = {0x0f,0xb6,0xbd,0xc0,0x02,0,0,0x40,0x84,0xff};
    AddMidHook(0x021B2409, shadow, sizeof shadow, Shadow, "Visibility::Shadow");
    int want = query(WantJobs,0);
    if (want <= 4 || want > 8) return;
    requested = static_cast<unsigned>(want);
    const uint8_t alloc[] = {0xba,0x88,0x48,0x06,0,0xe8,0x4a,0x6a,0x4a,0xff};
    const uint8_t ctor[] = {0xbd,4,0,0,0,0x48,0x8b,0xcb};
    const uint8_t index[] = {0x45,0x89,0xbe,0x14,0x92,0x01,0};
    const uint8_t loop[] = {0x45,0x8b,0xe6,0x45,0x8d,0x6e,4};
    const uint8_t worker[] = {0xc7,0x44,0x24,0x40,4,0,0,0};
    const uint8_t merge[] = {0x41,0xbe,3,0,0,0};
    // If any signature changes, all callbacks keep the original four tiles.
    enabled = AddMidHook(0x021B138C, alloc, sizeof alloc, Allocate, "Visibility::Allocate") &&
        AddMidHook(0x021B13AD, ctor, sizeof ctor, Construct, "Visibility::Construct") &&
        AddMidHook(0x021B143B, index, sizeof index, InitIndexes, "Visibility::Index") &&
        AddMidHook(0x021B1CAB, loop, sizeof loop, Single, "Visibility::Single") &&
        AddMidHook(0x021B1E12, loop, sizeof loop, Multi, "Visibility::Multi") &&
        AddMidHook(0x021B3C02, worker, sizeof worker, Worker, "Visibility::Worker") &&
        AddMidHook(0x021B218C, merge, sizeof merge, Merge, "Visibility::Merge");
}
