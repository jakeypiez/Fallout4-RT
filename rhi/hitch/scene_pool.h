// scene_pool.h: the small pool for work a thread waits for (hitch\scene_jobs.inl; F4RHI_RTWORKERS / F4RHI_SCENEJOBS).
// A file of its own so that rhi\hitch\test\pool_test.cpp can run it without the renderer.
//
// Run(count, fn): fn(chunk) for every chunk in 0..count-1, on the caller and the helpers; returns when all are done.
//
// hitch-s1c: HOW A CHUNK IS HANDED OUT. One atomic word holds the pass's number, its chunk count and the next chunk
// not yet taken; a chunk is taken by compare-and-swap on that word. So a thread can only take chunk i of the pass
// whose count it has just read, and each chunk is taken exactly once. (Before: three separate stores published a
// pass, `left`, `next`, `count`, and a helper took `next.fetch_add(1)` and then compared it with `count`. A helper
// that came by between the store of `next` and the store of `count` took chunk 0 and dropped it against the old
// count 0: nobody ran it, `left` never reached 0 and Run spun for good, holding whatever its caller held: the hang
// in the game of 2026-12-24, the feed's thread in its read-ahead with the instance table, the main thread waiting
// for the table. The mirror case ran a chunk twice and let Run return with a chunk still being written.)
// Helpers come by at any time: one that slept through passes wakes within 100 ms and looks for work.
//
// Run is for one thread at a time (in the DLL: whoever holds the instance table). A second caller meanwhile does
// its chunks itself, on its own thread, and says so once.
//
// The wait at the end of Run is for helpers INSIDE a chunk: a short spin, then yields, then a wait on left. After 2 s
// a log line says how many chunks are outstanding, every 5 s after. It cannot be given up: the chunk is running on
// another thread and writes the caller's data. What cannot happen any more is a wait for a chunk nobody has.
#pragma once
#include <windows.h>
#include <atomic>
#include <vector>
#include <intrin.h>
#pragma comment(lib, "Synchronization.lib")

namespace scenejobs {

struct Pool {
    enum : unsigned long long { kIndexBits = 20, kIndexMask = (1ull << kIndexBits) - 1 };   // word: pass << 40 | count << 20 | next
    int (*helpers)(); void (*log)(const char*, ...);
    std::vector<HANDLE> threads; HANDLE wake = nullptr; SRWLOCK runLock = SRWLOCK_INIT;
    std::atomic<unsigned long long> word{ 0 }; std::atomic<int> left{ 0 }, generation{ 0 }; unsigned long long pass = 0;
    void (*fn)(int, void*) = nullptr; void* arg = nullptr;   // written before the pass's word, read after a chunk of it was taken
    std::atomic<unsigned long long> warmAt{ 0 }, workTicks{ 0 }, spinSpent{ 0 }; unsigned long long spinTicks = 0;   // workTicks: inside chunks, every thread; spinSpent: helpers waiting for a pass without sleeping
    std::atomic<long> passes{ 0 }, longWaits{ 0 }, serial{ 0 };   // serial: passes a second caller ran by itself
    Pool(int (*h)(), void (*l)(const char*, ...)) : helpers(h), log(l) {}

    void Start() { if ((int)threads.size() >= helpers()) return; if (!wake) wake = CreateSemaphoreA(nullptr, 0, 64, nullptr);
                   if (!spinTicks) { LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); const unsigned long long t0 = __rdtsc(); do QueryPerformanceCounter(&b); while (b.QuadPart - a.QuadPart < f.QuadPart / 500); spinTicks = (__rdtsc() - t0) / 2; }   // 1 ms of the counter
                   while ((int)threads.size() < helpers()) threads.push_back(CreateThread(nullptr, 0, Thread, this, 0, nullptr)); }
    // No pass is coming for a while: the helpers sleep at once.
    void Rest() { warmAt.store(0, std::memory_order_relaxed); }
    // The build has begun: the helpers are woken now, so that they are spinning when the work comes.
    void Warm() { Start(); warmAt.store(__rdtsc(), std::memory_order_relaxed); if (!threads.empty()) ReleaseSemaphore(wake, (LONG)threads.size(), nullptr); }
    static DWORD WINAPI Thread(void* p)
    {
        Pool& pool = *static_cast<Pool*>(p); int seen = 0;
        for (;;) {
            // a spin first: for up to 1 ms after Warm (the build has begun, work is a moment away) or after a pass, else none.
            // Waking from the semaphore costs more than a pass's share, on a busy machine several times more.
            const unsigned long long s0 = __rdtsc();
            for (int spin = 0; pool.generation.load(std::memory_order_acquire) == seen; ++spin) { YieldProcessor(); if ((spin & 63) == 63 && __rdtsc() - pool.warmAt.load(std::memory_order_relaxed) > pool.spinTicks) break; }
            pool.spinSpent.fetch_add(__rdtsc() - s0, std::memory_order_relaxed);
            if (pool.generation.load(std::memory_order_acquire) == seen) { WaitForSingleObject(pool.wake, 100); continue; }
            seen = pool.generation.load(std::memory_order_acquire); pool.Work();
        }
    }
    // The next chunk of the pass that is on, or -1.
    int Take()
    {
        for (unsigned long long w = word.load(std::memory_order_acquire);;) {
            const unsigned long long next = w & kIndexMask, count = (w >> kIndexBits) & kIndexMask;
            if (next >= count) return -1;
            if (word.compare_exchange_weak(w, w + 1, std::memory_order_acq_rel, std::memory_order_acquire)) return (int)next;
        }
    }
    void Work()
    {
        const unsigned long long t0 = __rdtsc(); bool any = false;
        for (;;) {
            const int i = Take(); if (i < 0) break;
            any = true; fn(i, arg);
            // Only the caller holding runLock can be waiting. Publish the last chunk's writes before waking it.
            if (left.fetch_sub(1, std::memory_order_acq_rel) == 1) WakeByAddressSingle(&left);
        }
        if (any) workTicks.fetch_add(__rdtsc() - t0, std::memory_order_relaxed);
    }
    void Run(int chunks, void (*f)(int, void*), void* a)
    {
        if (chunks <= 0) return;
        if (chunks > (int)kIndexMask || !TryAcquireSRWLockExclusive(&runLock)) {   // another thread's pass is on (or a count the word cannot hold): this caller's chunks on its own thread
            if (serial.fetch_add(1) == 0 && log) log("scene jobs: a pass of %d chunks was run by its caller alone (another thread's pass was on)", chunks);
            for (int i = 0; i < chunks; ++i) f(i, a); return;
        }
        Start(); warmAt.store(__rdtsc(), std::memory_order_relaxed); passes.fetch_add(1, std::memory_order_relaxed);
        fn = f; arg = a; left.store(chunks, std::memory_order_release);
        word.store(++pass << 40 | (unsigned long long)chunks << kIndexBits, std::memory_order_release);   // the pass is on from this one store
        generation.fetch_add(1, std::memory_order_release);
        if (chunks > 1 && !threads.empty()) ReleaseSemaphore(wake, (LONG)threads.size(), nullptr);
        Work();
        if (left.load(std::memory_order_acquire) > 0) {   // helpers are inside their last chunks
            const unsigned long long s0 = __rdtsc(); const unsigned long long spin = spinTicks ? spinTicks / 4 : 1000000;   // a quarter of a millisecond
            while (left.load(std::memory_order_acquire) > 0 && __rdtsc() - s0 < spin) YieldProcessor();
            if (left.load(std::memory_order_acquire) > 0) {
                const ULONGLONG t0 = GetTickCount64(); ULONGLONG said = 0;
                for (int n = 0; left.load(std::memory_order_acquire) > 0; ++n) {
                    if (n < 64) SwitchToThread();
                    else {
                        // Sleep(1) can strand the frame thread until the next timer tick, even for a sub-ms job.
                        // A finish before we park changes the value, so WaitOnAddress returns without sleeping.
                        // Keep a timeout for the diagnostic below and recheck left on every wake.
                        int pending = left.load(std::memory_order_acquire);
                        if (pending > 0) WaitOnAddress(&left, &pending, sizeof pending, 100);
                    }
                    const ULONGLONG waited = GetTickCount64() - t0;
                    if (waited >= 2000 && waited - said >= (said ? 5000u : 2000u)) { said = waited; longWaits.fetch_add(1);
                        if (log) log("scene jobs: a pass of %d chunks has waited %.1f s for %d chunk(s) a helper is inside of (the helper is held up: a lock, or the machine)", chunks, waited / 1000.0, left.load()); }
                }
            }
        }
        word.store(pass << 40, std::memory_order_release);   // (count 0: nothing to take until the next pass)
        ReleaseSRWLockExclusive(&runLock);
    }
};

}   // namespace scenejobs
