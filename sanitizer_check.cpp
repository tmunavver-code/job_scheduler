// ---------------------------------------------------------------------------
// sanitizer_check.cpp
//
// A separate, deliberately small program that hammers the queues and the
// thread pool so that ThreadSanitizer and friends have something to inspect.
//
// Why this file exists
// --------------------
// "It ran and the numbers looked right" is not evidence that concurrent code
// is correct. A race condition can hide for thousands of runs and then fire in
// production. The sanitizers are how you actually check: they instrument every
// memory access and report any pair of unsynchronised accesses to the same
// address, whether or not the bug happened to show up in the output.
//
// This program does NOT include RaceConditionDemo.hpp, because that file
// contains an intentional race -- mixing it in here would bury any real
// finding in expected noise.
//
// Run it with:
//      make tsan && ./tsan_check     # data races
//      make asan && ./asan_check     # use-after-free, leaks, overflows
//
// A clean run prints nothing but the summary line at the end. Any
// "WARNING: ThreadSanitizer: data race" output is a real bug to go and fix.
// ---------------------------------------------------------------------------

#include "Job.hpp"
#include "Jobs.hpp"
#include "JobQueue.hpp"
#include "BlockingJobQueue.hpp"
#include "BlockingTaskQueue.hpp"
#include "ThreadPool.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

namespace {

// Several producers and several consumers pounding the Phase 2 queue at once.
void stressJobQueue() {
    JobQueue  queue;
    const int producers     = 4;
    const int perProducer   = 500;
    const int totalExpected = producers * perProducer;

    std::atomic<int>         consumed{0};
    std::vector<std::thread> threads;

    for (int p = 0; p < producers; ++p) {
        threads.emplace_back([&queue, perProducer] {
            for (int i = 0; i < perProducer; ++i) {
                queue.push(std::make_unique<SumRangeJob>(1, 50));
            }
        });
    }

    for (int c = 0; c < 3; ++c) {
        threads.emplace_back([&queue, &consumed, totalExpected] {
            while (consumed.load(std::memory_order_relaxed) < totalExpected) {
                std::unique_ptr<Job> job = queue.tryPop();
                if (job) {
                    job->run();
                    consumed.fetch_add(1, std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }

    for (std::thread& t : threads) t.join();

    assert(consumed.load() == totalExpected);
    std::cout << "  JobQueue:         " << consumed.load()
              << " jobs through 4 producers / 3 consumers\n";
}

// Same for the Phase 3 blocking queue, including the shutdown path -- shutdown
// races are a classic source of both lost jobs and hangs.
void stressBlockingQueue() {
    BlockingJobQueue queue;
    const int        producers   = 4;
    const int        perProducer = 500;

    std::atomic<int>         pushed{0};
    std::atomic<int>         consumed{0};
    std::vector<std::thread> threads;

    for (int c = 0; c < 3; ++c) {
        threads.emplace_back([&queue, &consumed] {
            for (;;) {
                std::unique_ptr<Job> job = queue.pop();
                if (!job) return;         // shut down and drained
                job->run();
                consumed.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    std::vector<std::thread> producerThreads;
    for (int p = 0; p < producers; ++p) {
        producerThreads.emplace_back([&queue, &pushed, perProducer] {
            for (int i = 0; i < perProducer; ++i) {
                if (queue.push(std::make_unique<SumRangeJob>(1, 50))) {
                    pushed.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (std::thread& t : producerThreads) t.join();
    queue.shutdown();
    for (std::thread& t : threads) t.join();

    // The real invariant: shutdown drains, so nothing accepted is ever lost.
    assert(pushed.load() == consumed.load());
    std::cout << "  BlockingJobQueue: pushed " << pushed.load()
              << ", consumed " << consumed.load()
              << " (equal, so shutdown drained cleanly)\n";
}

// The thread pool, with concurrent submitters and a monitor thread reading the
// atomic counters the whole time.
void stressThreadPool() {
    ThreadPool pool(4);

    const int submitters   = 3;
    const int perSubmitter = 200;

    std::vector<std::thread>                          threads;
    std::vector<std::vector<std::future<JobResult>>>  perThreadFutures(submitters);
    std::atomic<bool>                                 monitorStop{false};

    // Reads the metrics continuously. If the counters were not properly atomic
    // this is where TSan would catch it. It also checks the invariant the
    // assignment's tips mention: no negative counts. inFlight() going below
    // zero was a real bug (see ThreadPool::inFlight), so it is asserted here
    // on every single read.
    std::atomic<long long> lowestInFlight{0};
    std::thread monitor([&pool, &monitorStop, &lowestInFlight] {
        while (!monitorStop.load(std::memory_order_relaxed)) {
            long long f = pool.inFlight();
            assert(f >= 0);
            if (f < lowestInFlight.load()) lowestInFlight.store(f);
            std::this_thread::yield();
        }
    });

    for (int s = 0; s < submitters; ++s) {
        threads.emplace_back([&pool, &perThreadFutures, s, perSubmitter] {
            for (int i = 0; i < perSubmitter; ++i) {
                perThreadFutures[s].push_back(
                    pool.submitJob(std::make_unique<SumRangeJob>(1, 200)));
            }
        });
    }

    for (std::thread& t : threads) t.join();

    int collected = 0;
    for (auto& futures : perThreadFutures) {
        for (std::future<JobResult>& f : futures) {
            JobResult r = f.get();
            assert(r.success);
            ++collected;
        }
    }

    monitorStop.store(true, std::memory_order_relaxed);
    monitor.join();

    const long long expected = static_cast<long long>(submitters) * perSubmitter;
    assert(collected == expected);
    assert(pool.submitted() == expected);
    assert(pool.completed() == expected);
    assert(pool.inFlight() == 0);

    pool.shutdown();
    pool.shutdown();   // calling it twice must be harmless

    assert(lowestInFlight.load() >= 0);
    std::cout << "  ThreadPool:       " << collected
              << " jobs from 3 concurrent submitters, counters agree, "
                 "inFlight never negative\n";
}

// The pool's own queue: concurrent pushes at both priorities, several
// consumers, then shutdown. Every task accepted must run exactly once.
void stressBlockingTaskQueue() {
    BlockingTaskQueue        queue;
    std::atomic<int>         ran{0};
    std::atomic<int>         accepted{0};
    std::vector<std::thread> consumers;

    for (int c = 0; c < 3; ++c) {
        consumers.emplace_back([&queue] {
            for (;;) {
                Task t = queue.pop();
                if (!t) return;          // shut down and drained
                t();
            }
        });
    }

    std::vector<std::thread> producers;
    for (int p = 0; p < 4; ++p) {
        producers.emplace_back([&queue, &ran, &accepted, p] {
            for (int i = 0; i < 400; ++i) {
                Priority pr = (i % 3 == 0) ? Priority::High : Priority::Normal;
                if (queue.push([&ran] { ran.fetch_add(1); }, pr)) {
                    accepted.fetch_add(1);
                }
            }
            (void)p;
        });
    }
    for (std::thread& t : producers) t.join();
    queue.shutdown();
    for (std::thread& t : consumers) t.join();

    assert(ran.load() == accepted.load());
    std::cout << "  BlockingTaskQueue: " << ran.load()
              << " tasks at two priorities, each ran exactly once\n";
}

// Phase 6 under the sanitizers: shutdown while cancellable jobs are mid-run,
// plus the wait_for timeout path and a priority submit.
void stressShutdownCancelAndTimeout() {
    using namespace std::chrono_literals;
    for (int round = 0; round < 5; ++round) {
        ThreadPool pool(4);
        std::vector<std::future<JobResult>> futures;
        for (int i = 0; i < 8; ++i) {
            futures.push_back(pool.submitJob(
                std::make_unique<CancellableCountJob>(i, 50, pool.stopFlag()),
                i % 2 ? Priority::High : Priority::Normal));
        }
        std::future<int> quick = pool.submit([] { return 7; }, Priority::High);
        if (quick.wait_for(2s) == std::future_status::ready) {
            assert(quick.get() == 7);
        }
        std::this_thread::sleep_for(30ms);
        pool.shutdown();                 // jobs see stopRequested and return
        for (std::future<JobResult>& f : futures) f.get();
        assert(pool.inFlight() == 0);
        assert(pool.completed() == pool.submitted());
    }
    std::cout << "  shutdown+cancel:  5 rounds of shutdown mid-run, all futures "
                 "filled, counters balanced\n";
}

// Exceptions thrown inside workers must not corrupt the pool's bookkeeping.
void stressFailingJobs() {
    ThreadPool pool(4);

    std::vector<std::future<JobResult>> futures;
    for (int i = 0; i < 200; ++i) {
        futures.push_back(pool.submitJob(std::make_unique<FailingJob>("nope")));
    }

    int failures = 0;
    for (std::future<JobResult>& f : futures) {
        if (!f.get().success) ++failures;
    }

    assert(failures == 200);
    assert(pool.completed() == 200);
    assert(pool.failed() == 200);

    std::cout << "  failure path:     200 throwing jobs, pool survived, "
              << pool.failed() << " counted as failed\n";
}

// Build and destroy pools repeatedly. Shutdown-and-join bugs tend to show up
// only under this kind of churn.
void stressPoolLifecycle() {
    for (int round = 0; round < 25; ++round) {
        ThreadPool pool(4);
        std::vector<std::future<JobResult>> futures;
        for (int i = 0; i < 20; ++i) {
            futures.push_back(
                pool.submitJob(std::make_unique<SumRangeJob>(1, 100)));
        }
        // Destructor runs here without an explicit shutdown() -- it must still
        // drain, join every worker, and leave no thread behind.
    }
    std::cout << "  lifecycle:        25 pools created and destroyed cleanly\n";
}

}  // namespace

int main() {
    std::cout << "sanitizer_check: exercising the concurrent data structures\n";

    stressJobQueue();
    stressBlockingQueue();
    stressBlockingTaskQueue();
    stressThreadPool();
    stressShutdownCancelAndTimeout();
    stressFailingJobs();
    stressPoolLifecycle();

    std::cout << "all checks passed\n";
    return 0;
}
