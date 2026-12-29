// pool_test.cpp: the hand-out of chunks in the scene's helper pool (rhi\hitch\scene_pool.h), without the renderer or
// the graphics card. Thousands of small passes a second from one thread, helpers coming by at any time.
// IT MUST NOT DISTURB A GAME RUNNING BESIDE IT: four threads at most (the caller, two helpers by default, one busy
// thread), all at below-normal priority and kept off the first eight logical processors, sharing two processors so
// that they take each other off in the middle of a pass (which is what the fault needs, not a loaded machine).
//
//   pool_test new [seconds] [helpers]   the pool as it is: every chunk of every pass runs exactly once, no pass waits
//   pool_test tail                      time the caller's wake after a helper finishes a delayed last chunk
//   pool_test old [seconds] [helpers]   the hand-out as it was before hitch-s1c (kept here, nowhere else): a chunk is
//                                       dropped (the pass never ends: the hang of 2026-12-24) or runs twice
// A watchdog ends the program when no pass has finished for 5 s. Exit code 0: nothing wrong was seen; 1: a hang or a
// chunk that did not run exactly once.
#include "../scene_pool.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>

static int g_helpers = 2;
static int Helpers() { return g_helpers; }
static void Log(const char* fmt, ...) { va_list a; va_start(a, fmt); printf("  log: "); vprintf(fmt, a); printf("\n"); va_end(a); }

// Ensure a helper takes a chunk and give it more work than the caller's short spin covers.
// Only check completion for correctness. Timing depends on the scheduler and the timer resolution.
struct Tail {
    DWORD caller = GetCurrentThreadId();
    HANDLE started = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    LARGE_INTEGER freq{}, finished{};
    std::atomic<int> calls{ 0 };
};
static void DelayedChunk(int, void* p)
{
    auto& t = *static_cast<Tail*>(p);
    if (GetCurrentThreadId() == t.caller) {
        SetEvent(t.started);
        if (WaitForSingleObject(t.ready, 2000) != WAIT_OBJECT_0) ExitProcess(1);
    } else {
        if (WaitForSingleObject(t.started, 2000) != WAIT_OBJECT_0) ExitProcess(1);
        SetEvent(t.ready);
        LARGE_INTEGER start, now; QueryPerformanceCounter(&start);
        do { YieldProcessor(); QueryPerformanceCounter(&now); } while (now.QuadPart - start.QuadPart < t.freq.QuadPart / 1000);
        QueryPerformanceCounter(&t.finished);
    }
    ++t.calls;
}
static int TestTail()
{
    g_helpers = 1;
    static scenejobs::Pool pool(Helpers, Log);
    Tail t; QueryPerformanceFrequency(&t.freq);
    if (!t.started || !t.ready) return 1;
    double total = 0, worst = 0;
    const int runs = 96;
    for (int i = 0; i < runs; ++i) {
        t.calls = 0; t.finished.QuadPart = 0;
        pool.Run(2, DelayedChunk, &t);
        LARGE_INTEGER done; QueryPerformanceCounter(&done);
        if (t.calls != 2 || !t.finished.QuadPart) return 1;
        const double ms = 1000.0 * (done.QuadPart - t.finished.QuadPart) / t.freq.QuadPart;
        total += ms; if (ms > worst) worst = ms;
    }
    CloseHandle(t.started); CloseHandle(t.ready);
    printf("RESULT pool (tail): %d passes, mean wake %.3f ms, worst %.3f ms -> PASS\n", runs, total / runs, worst);
    return 0;
}

// The hand-out before hitch-s1c, as it was in hitch\scene_jobs.inl (the three stores of Run and the fetch_add of Work).
struct OldPool {
    std::vector<HANDLE> threads; HANDLE wake = nullptr; std::atomic<int> next{ 0 }, left{ 0 }, generation{ 0 }, count{ 0 }; void (*fn)(int, void*) = nullptr; void* arg = nullptr;
    std::atomic<unsigned long long> warmAt{ 0 }; unsigned long long spinTicks = 0;
    void Start() { if ((int)threads.size() >= Helpers()) return; if (!wake) wake = CreateSemaphoreA(nullptr, 0, 64, nullptr);
                   if (!spinTicks) { LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); const unsigned long long t0 = __rdtsc(); do QueryPerformanceCounter(&b); while (b.QuadPart - a.QuadPart < f.QuadPart / 500); spinTicks = (__rdtsc() - t0) / 2; }
                   while ((int)threads.size() < Helpers()) threads.push_back(CreateThread(nullptr, 0, Thread, this, 0, nullptr)); }
    static DWORD WINAPI Thread(void* p)
    {
        OldPool& pool = *static_cast<OldPool*>(p); int seen = 0;
        for (;;) {
            for (int spin = 0; pool.generation.load(std::memory_order_acquire) == seen; ++spin) { YieldProcessor(); if ((spin & 63) == 63 && __rdtsc() - pool.warmAt.load(std::memory_order_relaxed) > pool.spinTicks) break; }
            if (pool.generation.load(std::memory_order_acquire) == seen) { WaitForSingleObject(pool.wake, 100); continue; }
            seen = pool.generation.load(std::memory_order_acquire); pool.Work();
        }
    }
    void Work() { for (;;) { const int i = next.fetch_add(1); if (i >= count.load(std::memory_order_acquire)) break; fn(i, arg); left.fetch_sub(1); } }
    void Run(int chunks, void (*f)(int, void*), void* a)
    {
        if (chunks <= 0) return;
        Start(); warmAt.store(__rdtsc(), std::memory_order_relaxed);
        fn = f; arg = a; left.store(chunks); next.store(0); count.store(chunks, std::memory_order_release); generation.fetch_add(1, std::memory_order_release);
        if (chunks > 1 && !threads.empty()) ReleaseSemaphore(wake, (LONG)threads.size(), nullptr);
        Work();
        while (left.load(std::memory_order_acquire) > 0) YieldProcessor();
        count.store(0, std::memory_order_release); next.store(1 << 30);
    }
};

static std::atomic<int> g_ran[64]; static std::atomic<long long> g_passes{ 0 }; static std::atomic<int> g_chunksNow{ 0 }; static volatile bool g_done = false;
static void Chunk(int i, void*) { g_ran[i & 63].fetch_add(1); volatile unsigned x = 0; for (int k = 0; k < 40; ++k) x = x + (unsigned)k; }
static DWORD WINAPI Noise(void*) { volatile unsigned x = 0; while (!g_done) { for (int k = 0; k < 20000; ++k) x = x * 1664525u + 1013904223u; if ((x >> 20 & 15) == 0) Sleep(0); } return 0; }
static const char* g_which = "new"; static std::atomic<int>* g_left = nullptr;
static DWORD WINAPI Watchdog(void*)
{
    long long was = -1; int still = 0;
    while (!g_done) { Sleep(500); const long long now = g_passes.load(); if (now != was) { was = now; still = 0; continue; }
        if (++still >= 10) { printf("RESULT pool (%s): HUNG: no pass has finished for 5 s; pass %lld of %d chunks is waiting for %d chunk(s) that no thread is running\n", g_which, now + 1, g_chunksNow.load(), g_left ? g_left->load() : -1); fflush(stdout); ExitProcess(1); } }
    return 0;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    g_which = argc > 1 ? argv[1] : "new"; const double seconds = argc > 2 ? atof(argv[2]) : 20; if (argc > 3) g_helpers = atoi(argv[3]);
    if (!strcmp(g_which, "tail")) {
        g_chunksNow = 2;
        CloseHandle(CreateThread(0, 0, Watchdog, 0, 0, 0));
        const int result = TestTail();
        g_done = true;
        return result;
    }
    const bool old = !strcmp(g_which, "old");
    static OldPool oldPool; static scenejobs::Pool pool(Helpers, Log); g_left = old ? &oldPool.left : &pool.left;
    if (g_helpers < 1) g_helpers = 1; if (g_helpers > 2) g_helpers = 2;   // (four threads in all)
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    { SYSTEM_INFO si; GetSystemInfo(&si); const int n = (int)si.dwNumberOfProcessors; DWORD_PTR mask = 0;   // the last two logical processors, never one of the first eight
      if (n >= 10) mask = (DWORD_PTR)3 << (n - 2); else if (n > 8) mask = (DWORD_PTR)1 << (n - 1);
      if (!mask || !SetProcessAffinityMask(GetCurrentProcess(), mask)) { printf("pool_test: this machine has no logical processor past the first eight to run on (%d): not run\n", n); return 2; } }
    const int noise = 1;
    for (int i = 0; i < noise; ++i) CloseHandle(CreateThread(0, 0, Noise, 0, 0, 0));
    CloseHandle(CreateThread(0, 0, Watchdog, 0, 0, 0));
    printf("pool_test %s: %d helpers, %d busy threads beside them, %.0f s\n", g_which, g_helpers, noise, seconds);
    LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    long long wrong = 0, twice = 0, never = 0; unsigned seed = 1;
    for (;;) {
        seed = seed * 1664525u + 1013904223u; const int chunks = 1 + (int)(seed >> 24) % 9;   // 1 to 9 chunks: as the read-ahead's runs and the walk's
        for (int i = 0; i < chunks; ++i) g_ran[i].store(0);
        g_chunksNow = chunks;
        if (old) oldPool.Run(chunks, Chunk, nullptr); else pool.Run(chunks, Chunk, nullptr);
        for (int i = 0; i < chunks; ++i) { const int n = g_ran[i].load(); if (n != 1) { ++wrong; if (n > 1) ++twice; else ++never; } }
        const long long done = g_passes.fetch_add(1) + 1;
        if ((done & 1023) == 0) { QueryPerformanceCounter(&t); if ((double)(t.QuadPart - t0.QuadPart) / f.QuadPart >= seconds) break; if (old && wrong) break; }
        if ((seed >> 8 & 255) == 0) Sleep(0);
    }
    g_done = true;
    printf("RESULT pool (%s): %lld passes; chunks that did not run exactly once when their pass returned: %lld (%lld ran twice or were still running, %lld not yet)%s -> %s\n", g_which, g_passes.load(), wrong, twice, never,
        old ? "" : "; passes that waited 2 s or more for a helper: ", wrong ? "FAILED" : "PASS");
    if (!old) printf("  long waits %ld, passes run by a second caller alone %ld\n", pool.longWaits.load(), pool.serial.load());
    return wrong ? 1 : 0;
}
