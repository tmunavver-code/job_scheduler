#pragma once
// ---------------------------------------------------------------------------
// RaceConditionDemo.hpp  --  Phase 5 (companion to the deadlock demo)
//
// A deadlock stops your program. A race condition is worse in a way: the
// program keeps running and quietly gives you the wrong answer.
//
// The demo below has several threads increment the same counter a fixed number
// of times. The total is known in advance, so any shortfall is visible.
//
// Why ++counter is not safe
// -------------------------
// It looks like one operation but it is three:
//
//      read counter from memory into a register
//      add 1
//      write it back
//
// Two threads can read the same old value, both add 1, and both write back the
// same new value -- two increments, one unit of progress. The increment that
// vanished is a "lost update". It is invisible with one thread and invisible
// in a debugger that steps one line at a time, which is why these bugs survive
// code review and then show up in production.
//
// Two fixes, both shown:
//      std::mutex        - correct, general, costs a lock per operation
//      std::atomic<long> - correct, lock-free, and faster for a plain counter
//
// This is the reasoning behind using atomics for the thread pool's metrics
// instead of putting the counters under the pool's mutex.
// ---------------------------------------------------------------------------

#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace race_demo {

inline void run(int threadCount = 4, int incrementsPerThread = 200000) {
    const long long expected =
        static_cast<long long>(threadCount) * incrementsPerThread;

    // -------------------------------------------------------------------
    // 1. Broken: a plain long shared by every thread, no synchronisation.
    // -------------------------------------------------------------------
    // `volatile` here is a demonstration aid, NOT a fix.
    //
    // Without it, an optimising compiler is allowed to notice that the loop
    // body only touches one variable and rewrite the whole loop as a single
    // `counter += 200000`. That collapses 200,000 chances to lose an update
    // into one, and the bug stops reproducing -- which would quietly defeat
    // the point of the demo.
    //
    // volatile forces a real load and a real store on every iteration, so the
    // window stays open. What it does NOT do is make the read-modify-write
    // indivisible, or stop the CPU reordering anything. Reaching for volatile
    // to make shared data thread-safe is one of the most common beginner
    // mistakes in C++, and the wrong answer below is the proof.
    volatile long long unsafeCounter = 0;
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < threadCount; ++t) {
            threads.emplace_back([&unsafeCounter, incrementsPerThread] {
                for (int i = 0; i < incrementsPerThread; ++i) {
                    ++unsafeCounter;      // <-- the bug: three steps, not one
                }
            });
        }
        for (std::thread& th : threads) th.join();
    }

    // -------------------------------------------------------------------
    // 2. Fixed with a mutex.
    // -------------------------------------------------------------------
    long long  mutexCounter = 0;
    std::mutex counterMutex;
    auto       mutexStart = std::chrono::steady_clock::now();
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < threadCount; ++t) {
            threads.emplace_back(
                [&mutexCounter, &counterMutex, incrementsPerThread] {
                    for (int i = 0; i < incrementsPerThread; ++i) {
                        std::lock_guard<std::mutex> lock(counterMutex);
                        ++mutexCounter;
                    }
                });
        }
        for (std::thread& th : threads) th.join();
    }
    auto mutexMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - mutexStart)
                       .count();

    // -------------------------------------------------------------------
    // 3. Fixed with an atomic.
    //
    // fetch_add is a single instruction the CPU guarantees is indivisible, so
    // the read-modify-write can never be split by another thread. No lock, no
    // blocking, no chance of a lost update.
    // -------------------------------------------------------------------
    std::atomic<long long> atomicCounter{0};
    auto                   atomicStart = std::chrono::steady_clock::now();
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < threadCount; ++t) {
            threads.emplace_back([&atomicCounter, incrementsPerThread] {
                for (int i = 0; i < incrementsPerThread; ++i) {
                    atomicCounter.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        for (std::thread& th : threads) th.join();
    }
    auto atomicMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - atomicStart)
                        .count();

    std::cout << "  " << threadCount << " threads x " << incrementsPerThread
              << " increments, expected total " << expected << "\n";
    const long long unsafeFinal = unsafeCounter;
    std::cout << "    unsafe ++counter : " << unsafeFinal;
    if (unsafeFinal != expected) {
        const double lostPct =
            100.0 * static_cast<double>(expected - unsafeFinal) /
            static_cast<double>(expected);
        std::cout << "   <-- WRONG, lost " << (expected - unsafeFinal)
                  << " increments (" << static_cast<int>(lostPct) << "%)\n";
    } else {
        std::cout << "   (happened to be correct this run -- run it again;\n"
                     "        a race that does not fire is still a bug)\n";
    }
    std::cout << "    with std::mutex  : " << mutexCounter << "   correct, took "
              << mutexMs << " ms\n";
    std::cout << "    with std::atomic : "
              << atomicCounter.load() << "   correct, took " << atomicMs
              << " ms\n";
}

}  // namespace race_demo
