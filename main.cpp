// ---------------------------------------------------------------------------
// main.cpp
//
// Runs every phase of the assignment in order, plus the optional extensions,
// printing what happens so the output doubles as the run log the assignment
// asks for (see sample_output.txt).
//
// Build:   make
//    or:   g++ -std=gnu++17 -O2 -pthread main.cpp -o concurrent_jobs
//
// Run:     ./concurrent_jobs                   all phases + extensions + benchmark
//          ./concurrent_jobs --bench           only the benchmark
//          ./concurrent_jobs --real-deadlock   the genuine hanging deadlock
// ---------------------------------------------------------------------------

#include "Job.hpp"
#include "Jobs.hpp"
#include "Log.hpp"
#include "SingleThreadJobEngine.hpp"
#include "JobQueue.hpp"
#include "BlockingJobQueue.hpp"
#include "BlockingTaskQueue.hpp"
#include "ThreadPool.hpp"
#include "DeadlockDemo.hpp"
#include "RaceConditionDemo.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;   // lets us write 20ms, 1s, ...

void banner(const std::string& title) {
    std::cout << "\n==============================================================\n"
              << "  " << title << "\n"
              << "==============================================================\n";
}

// One readable line per result: success flag, message, value.
std::string describe(const JobResult& r) {
    std::string s = r.success ? "[ ok ]   " : "[ FAIL ] ";
    s += r.message;
    if (r.success) {
        s += "  ->  " + std::to_string(r.value);
    }
    return s;
}

long long elapsedMs(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start)
        .count();
}

// -------------------------------------------------------------------------
// PHASE 1 -- jobs and a single-threaded engine
// -------------------------------------------------------------------------
void phase1() {
    banner("PHASE 1  --  jobs and the single-threaded engine");

    // Three different job types held through ONE interface: std::unique_ptr<Job>.
    // The engine below never knows which concrete type it is running -- that
    // is the point of the abstract base class (the checklist's "can you
    // execute different jobs via the same Job* interface?").
    std::vector<std::unique_ptr<Job>> jobs;
    jobs.push_back(std::make_unique<SumRangeJob>(1, 5'000'000));
    jobs.push_back(std::make_unique<PrimeCountJob>(2, 50'000));
    jobs.push_back(std::make_unique<FailingJob>("disk is on fire"));

    SingleThreadJobEngine engine;
    auto                  start = Clock::now();

    std::cout << "  running three jobs on the calling thread, one after another:\n";
    for (const std::unique_ptr<Job>& job : jobs) {
        JobResult r = engine.executeAndCount(*job);   // FailingJob throws; engine catches
        std::cout << "    success=" << (r.success ? "true " : "false")
                  << "  value=" << std::setw(15) << std::left << r.value << std::right
                  << "  message=\"" << r.message << "\"\n";
    }

    std::cout << "  " << engine.executed() << " jobs executed, " << engine.failed()
              << " failed, " << elapsedMs(start) << " ms total\n";
    std::cout << "  the FailingJob threw an exception and the program carried on --\n"
                 "  the engine turned it into a failed JobResult.\n";
}

// -------------------------------------------------------------------------
// PHASE 2 -- a mutex-protected queue, consumed by polling
// -------------------------------------------------------------------------
void phase2() {
    banner("PHASE 2  --  shared queue with a mutex (polling consumer)");

    JobQueue  queue;
    const int jobCount = 100;

    // One producer thread fills the queue while the main thread drains it.
    std::thread producer([&queue] {
        for (int i = 0; i < jobCount; ++i) {
            queue.push(std::make_unique<SumRangeJob>(1, 1000 + i));
            // A tiny pause now and then so the consumer genuinely finds the
            // queue empty sometimes -- otherwise there would be nothing to see.
            if (i % 10 == 0) {
                std::this_thread::sleep_for(2ms);
            }
        }
        logging::line("  producer: pushed " + std::to_string(jobCount) + " jobs");
    });

    SingleThreadJobEngine engine;
    int                   consumed   = 0;
    int                   emptyPolls = 0;

    // The polling loop -- the thing Phase 3 exists to get rid of.
    while (consumed < jobCount) {
        std::unique_ptr<Job> job = queue.tryPop();
        if (!job) {
            ++emptyPolls;
            // Nothing there: sleep and ask again. Too long a sleep and jobs
            // wait around; too short and we burn CPU asking a question whose
            // answer is "no".
            std::this_thread::sleep_for(1ms);
            continue;
        }
        engine.executeNow(*job);
        ++consumed;
    }

    producer.join();

    std::cout << "  consumer: processed " << consumed << " jobs\n";
    std::cout << "  the consumer polled an empty queue " << emptyPolls
              << " times -- pure waste,\n  and exactly what the condition "
                 "variable in Phase 3 removes.\n";
}

// -------------------------------------------------------------------------
// PHASE 3 -- blocking queue with a condition variable
// -------------------------------------------------------------------------
void phase3() {
    banner("PHASE 3  --  blocking queue with a condition variable");

    BlockingJobQueue queue;
    const int        perProducer = 6;
    std::atomic<int> produced{0};

    // Two producers, so the queue takes concurrent pushes. Each one pauses a
    // few milliseconds between pushes, like real clients arriving over time.
    // That makes the log show the producer-consumer pattern working: a push,
    // then the sleeping consumer waking up to handle it.
    auto producerFn = [&queue, &produced](int producerId) {
        logging::threadName() = "producer " + std::to_string(producerId);
        for (int i = 0; i < perProducer; ++i) {
            long long hi = 20'000 + producerId * 1000 + i;
            if (queue.push(std::make_unique<PrimeCountJob>(2, hi))) {
                produced.fetch_add(1, std::memory_order_relaxed);
                logging::tagged("pushed PrimeCountJob[2," + std::to_string(hi) + "]");
            }
            std::this_thread::sleep_for(6ms);
        }
        logging::tagged("done");
    };

    // One consumer, blocking in pop(). No sleeping, no polling: it is asleep
    // whenever there is nothing to do and is woken the moment a job arrives.
    int         consumed = 0;
    std::thread consumer([&queue, &consumed] {
        logging::threadName() = "consumer";
        for (;;) {
            std::unique_ptr<Job> job = queue.pop();
            if (!job) {   // nullptr = shut down and drained
                logging::tagged("queue closed and empty, exiting");
                return;
            }
            JobResult r = job->run();
            ++consumed;
            logging::tagged(describe(r));
        }
    });

    std::thread p1(producerFn, 1);
    std::thread p2(producerFn, 2);

    p1.join();
    p2.join();

    // Both producers are done, so now it is safe to close the queue. The
    // consumer keeps going until it has drained the backlog, and only then
    // gets nullptr.
    logging::tagged("both producers finished, calling shutdown()");
    queue.shutdown();

    consumer.join();

    std::cout << "  produced " << produced.load() << ", consumed " << consumed
              << " -- every job pushed was processed, and every thread exited.\n";
}

// -------------------------------------------------------------------------
// PHASE 4 + 5A -- thread pool, futures, atomic metrics
// -------------------------------------------------------------------------
void phase4() {
    banner("PHASE 4  --  thread pool with futures");

    // --- 4a. Concurrent execution, made visible ------------------------------
    // Eight jobs on four workers, submitted as plain LAMBDAS (the checklist's
    // "can you submit lambdas?"). Each one logs when it starts and finishes,
    // with the worker's name and a timestamp. You should see four jobs start
    // at almost the same moment on four different workers, then the next four
    // start as those finish.
    {
        std::cout << "  4a. eight lambdas on four workers (watch the timestamps):\n";
        ThreadPool                          pool(4);
        std::vector<std::future<JobResult>> futures;

        for (int i = 1; i <= 8; ++i) {
            PrimeCountJob job(2, 300'000);
            futures.push_back(pool.submit([job, i]() mutable {
                logging::tagged("started  job " + std::to_string(i));
                JobResult r = job.run();
                logging::tagged("finished job " + std::to_string(i));
                return r;
            }));
        }
        for (std::future<JobResult>& f : futures) {
            f.get();
        }
    }

    // --- 4b. 50+ mixed jobs, periodic metrics, every result ------------------
    banner("PHASE 4 + 5A  --  50+ mixed jobs, live atomic metrics");

    ThreadPool pool(4);
    const int  jobCount = 52;
    std::vector<std::future<JobResult>> futures;
    futures.reserve(jobCount);

    auto start = Clock::now();
    for (int i = 0; i < jobCount; ++i) {
        if (i % 13 == 12) {
            futures.push_back(pool.submitJob(
                std::make_unique<FailingJob>("job " + std::to_string(i) + " blew up")));
        } else if (i % 2 == 0) {
            futures.push_back(pool.submitJob(std::make_unique<PrimeCountJob>(2, 200'000 + i)));
        } else {
            futures.push_back(pool.submitJob(std::make_unique<SumRangeJob>(1, 30'000'000 + i)));
        }
    }

    // Phase 5A: print the counters periodically while the workers are busy.
    // Reading them takes no lock, so this loop can never slow a worker down.
    std::cout << "  metrics sampled every 25 ms while the pool works:\n";
    for (;;) {
        long long done = pool.completed();
        std::cout << "    t=" << std::setw(4) << elapsedMs(start) << " ms   submitted="
                  << pool.submitted() << "  completed=" << std::setw(2) << done
                  << "  failed=" << pool.failed() << "  in flight=" << pool.inFlight()
                  << "\n";
        if (done == jobCount) break;
        std::this_thread::sleep_for(25ms);
    }

    // Collect every result. future.get() blocks until THAT job is done.
    std::cout << "  every result, in submission order:\n";
    int ok = 0, failedCount = 0;
    for (int i = 0; i < jobCount; ++i) {
        JobResult r = futures[i].get();
        if (r.success) ++ok; else ++failedCount;
        std::cout << "    #" << std::setw(2) << std::setfill('0') << i << std::setfill(' ')
                  << "  " << describe(r) << "\n";
    }

    std::cout << "  " << jobCount << " jobs in " << elapsedMs(start) << " ms: " << ok
              << " succeeded, " << failedCount << " failed\n";
    std::cout << "  final metrics: submitted=" << pool.submitted()
              << "  completed=" << pool.completed() << "  failed=" << pool.failed()
              << "  in flight=" << pool.inFlight() << "\n";

    // --- 4c. An exception travelling through a future ------------------------
    // submitJob catches exceptions for us. The raw submit() does not: if the
    // lambda throws, packaged_task stores the exception in the future and
    // future.get() throws it again here, on the caller's thread.
    std::cout << "  4c. a lambda that throws, submitted with the raw submit():\n";
    std::future<JobResult> boom = pool.submit([]() -> JobResult {
        FailingJob f("thrown on a worker thread");
        return f.run();
    });
    try {
        boom.get();
        std::cout << "    ERROR: expected an exception\n";
    } catch (const std::exception& e) {
        std::cout << "    caught on the main thread: \"" << e.what() << "\"\n";
    }

    pool.shutdown();
    std::cout << "  pool shut down, all 4 workers joined\n";
}

// -------------------------------------------------------------------------
// PHASE 5 -- the two classic concurrency bugs
// -------------------------------------------------------------------------
void phase5() {
    banner("PHASE 5B  --  race condition: the lost update");
    race_demo::run();

    banner("PHASE 5B  --  deadlock, and two fixes");
    std::cout << "  the bug:\n";
    deadlock_demo::runDeadlockProne();
    std::cout << "\n  the fixes:\n";
    deadlock_demo::runDeadlockFixed();
    std::cout << "\n  run ./concurrent_jobs --real-deadlock to see the version that "
                 "truly hangs.\n";
}

// -------------------------------------------------------------------------
// PHASE 6 -- graceful shutdown and cooperative cancellation
// -------------------------------------------------------------------------
void phase6() {
    banner("PHASE 6  --  graceful shutdown and cooperative cancellation");

    ThreadPool pool(4);

    // A deliberate mix, so both outcomes appear:
    //   4 short jobs: 10 ticks x 20 ms = ~200 ms  -> these should finish
    //   4 long jobs:  50 ticks x 20 ms = ~1 s     -> these should be cancelled
    // The four workers take the short ones first, finish them around 200 ms,
    // then start the long ones. Shutting down at 400 ms catches those mid-run.
    std::vector<std::future<JobResult>> futures;
    for (int i = 0; i < 4; ++i) {
        futures.push_back(pool.submitJob(
            std::make_unique<CancellableCountJob>(i, 10, pool.stopFlag())));
    }
    for (int i = 4; i < 8; ++i) {
        futures.push_back(pool.submitJob(
            std::make_unique<CancellableCountJob>(i, 50, pool.stopFlag())));
    }

    logging::tagged("submitted 4 short jobs (~200 ms) and 4 long jobs (~1000 ms)");
    std::this_thread::sleep_for(400ms);

    // shutdown() sets stopRequested (which the jobs watch), closes the queue
    // and joins the workers. The long jobs notice the flag and print that
    // they were cancelled -- from their own worker threads.
    logging::tagged("calling shutdown()");
    pool.shutdown();
    logging::tagged("shutdown() returned: every worker has exited");

    int finished = 0, cancelled = 0;
    for (std::future<JobResult>& f : futures) {
        if (f.get().success) ++finished; else ++cancelled;
    }
    std::cout << "  " << finished << " ran to completion, " << cancelled
              << " stopped early.\n"
                 "  Nothing was killed: each job checked the atomic flag and returned\n"
                 "  on its own. Cancellation in C++ threads is cooperative.\n";
    std::cout << "  final metrics: submitted=" << pool.submitted()
              << "  completed=" << pool.completed() << "  failed=" << pool.failed()
              << "  in flight=" << pool.inFlight() << "\n";

    // Submitting after shutdown is refused rather than silently ignored --
    // a caller waiting on a future that is never filled would hang forever.
    try {
        pool.submitJob(std::make_unique<SumRangeJob>(1, 10));
        std::cout << "  ERROR: submit after shutdown should have thrown\n";
    } catch (const std::exception& e) {
        std::cout << "  submit after shutdown correctly refused: " << e.what() << "\n";
    }
}

// -------------------------------------------------------------------------
// OPTIONAL EXTENSIONS -- timeout, priority jobs, clients and a server
// -------------------------------------------------------------------------
void extensions() {
    // --- Timeout API with future.wait_for ------------------------------------
    banner("EXTENSION  --  timeout with future.wait_for");
    {
        ThreadPool             pool(2);
        std::future<JobResult> slow = pool.submit([] {
            std::this_thread::sleep_for(350ms);
            return JobResult::ok("slow job finished", 42);
        });

        // wait_for waits AT MOST the given time, then tells us whether the
        // result is ready. Unlike get(), it never blocks forever -- so the
        // caller can give up, retry, or do something else in the meantime.
        int checks = 0;
        while (slow.wait_for(100ms) == std::future_status::timeout) {
            ++checks;
            logging::tagged("not ready after " + std::to_string(checks * 100) +
                            " ms -- doing other work, will check again");
        }
        logging::tagged("ready: " + describe(slow.get()));
    }

    // --- Priority jobs -----------------------------------------------------------
    banner("EXTENSION  --  priority jobs");
    {
        // One worker, so the order is fully predictable. We keep the worker
        // busy with a "blocker", queue three normal jobs, then one high-priority
        // job. Even though it was submitted LAST, the high job runs FIRST.
        ThreadPool pool(1);
        std::vector<std::future<int>> futures;

        futures.push_back(pool.submit([] {
            logging::tagged("blocker running (keeps the worker busy)");
            std::this_thread::sleep_for(150ms);
            return 0;
        }));
        std::this_thread::sleep_for(30ms);   // make sure the worker has taken it

        for (const char* name : {"normal A", "normal B", "normal C"}) {
            std::string n = name;
            futures.push_back(pool.submit([n] { logging::tagged("ran " + n); return 1; }));
        }
        futures.push_back(pool.submit(
            [] { logging::tagged("ran HIGH priority (submitted last)"); return 2; },
            Priority::High));

        logging::tagged("submitted: normal A, normal B, normal C, then HIGH");
        for (std::future<int>& f : futures) f.get();
        std::cout << "  the high-priority job jumped the queue. (Limitation: a steady\n"
                     "  stream of high jobs would starve the normal ones.)\n";
    }

    // --- Clients and a server ----------------------------------------------------
    banner("EXTENSION  --  client threads, thread pool as the server");
    {
        // Three "client" threads submit to the same pool at the same time and
        // each waits only for its OWN results. This is the shape of a real
        // backend: many request threads, one shared pool doing the work.
        ThreadPool               server(4);
        std::vector<std::thread> clients;

        for (int c = 1; c <= 3; ++c) {
            clients.emplace_back([&server, c] {
                logging::threadName() = "client " + std::to_string(c);
                std::vector<std::future<JobResult>> mine;
                for (int k = 0; k < 4; ++k) {
                    mine.push_back(server.submitJob(
                        std::make_unique<PrimeCountJob>(2, 100'000 * c + k)));
                }
                logging::tagged("sent 4 requests, waiting for replies");
                long long total = 0;
                for (std::future<JobResult>& f : mine) total += f.get().value;
                logging::tagged("got all 4 replies, total primes counted = " +
                                std::to_string(total));
            });
        }
        for (std::thread& t : clients) t.join();
        std::cout << "  server metrics: submitted=" << server.submitted()
                  << "  completed=" << server.completed() << "\n";
    }
}

// -------------------------------------------------------------------------
// BENCHMARK -- how much does the pool actually buy us?
//
// Three rules make the numbers trustworthy:
//
//   1. Compare like with like. Speedup is measured against the 1-WORKER POOL,
//      not against the plain loop. Both then run exactly the same code (a Job
//      called through the queue, the future and a virtual call), so the only
//      difference is the number of workers. The plain loop is a different
//      program: the compiler can see the exact job type there and optimise it
//      differently, and on some compilers it ends up ~20% faster or slower for
//      reasons that have nothing to do with threads. If a "speedup" ever comes
//      out above the number of cores, suspect the measurement first.
//   2. Warm up first, so the first measurement does not pay for the CPU
//      clocking up, caches filling and the allocator getting going.
//   3. Take the best of several runs. Other programs on the machine can only
//      ever make a run slower, never faster, so the fastest run is the
//      cleanest view of what the code itself costs.
// -------------------------------------------------------------------------
void benchmark() {
    banner("BENCHMARK  --  throughput at 1, 2, 4 and 8 workers");

    const int jobCount = 64;
    const int repeats  = 3;

    // Time one batch of identical CPU-bound jobs on a pool of `workers`.
    auto timePool = [jobCount](std::size_t workers) {
        ThreadPool pool(workers);
        auto       start = Clock::now();
        std::vector<std::future<JobResult>> futures;
        futures.reserve(jobCount);
        for (int i = 0; i < jobCount; ++i) {
            futures.push_back(pool.submitJob(std::make_unique<PrimeCountJob>(2, 300'000)));
        }
        for (std::future<JobResult>& f : futures) f.get();
        long long ms = elapsedMs(start);
        return ms > 0 ? ms : 1;   // never divide by zero
    };

    // Best (lowest) of `repeats` runs.
    auto bestOf = [repeats](auto measure) {
        long long best = measure();
        for (int r = 1; r < repeats; ++r) {
            long long t = measure();
            if (t < best) best = t;
        }
        return best;
    };

    std::cout << "  " << jobCount
              << " identical CPU-bound jobs (counting primes below 300,000)\n";
    std::cout << "  hardware threads reported by this machine: "
              << std::thread::hardware_concurrency() << "\n";
    std::cout << "  best of " << repeats << " runs each, after one warm-up run\n\n";

    timePool(1);   // warm-up, not measured

    // Reference only: the Phase 1 engine, no threads, no queue, no futures.
    long long engineMs = bestOf([jobCount] {
        auto                  start = Clock::now();
        SingleThreadJobEngine engine;
        for (int i = 0; i < jobCount; ++i) {
            PrimeCountJob job(2, 300'000);
            engine.executeNow(job);
        }
        long long ms = elapsedMs(start);
        return ms > 0 ? ms : 1;
    });

    long long oneWorkerMs = 0;
    for (std::size_t workers : {1u, 2u, 4u, 8u}) {
        long long ms = bestOf([&timePool, workers] { return timePool(workers); });
        if (workers == 1) oneWorkerMs = ms;
        double speedup = static_cast<double>(oneWorkerMs) / static_cast<double>(ms);

        std::ostringstream row;
        row << "    thread pool, " << workers << (workers == 1 ? " worker  " : " workers ")
            << ": " << std::setw(6) << ms << " ms   speedup " << std::fixed
            << std::setprecision(2) << speedup << "x";
        std::cout << row.str() << (workers == 1 ? "   (the reference)\n" : "\n");
    }

    std::cout << "    plain loop, no pool    : " << std::setw(6) << engineMs
              << " ms   (for reference only, see below)\n";

    std::cout << "\n  Reading these numbers honestly:\n"
                 "    - speedup = time with 1 worker / time with N workers. Same code on\n"
                 "      both sides, so it measures the threads and nothing else.\n"
                 "    - it grows until you run out of cores, then flattens: 8 workers on\n"
                 "      a 4-core machine does not beat 4.\n"
                 "    - the plain loop is a differently compiled program, so it can land\n"
                 "      a little faster or slower than 1 worker. Do not read that gap as\n"
                 "      the cost of the pool.\n"
                 "    - these jobs are pure CPU and share nothing: the best case. Jobs\n"
                 "      that fight over a lock scale far worse (Amdahl's law).\n";
}

}  // namespace

int main(int argc, char** argv) {
    logging::msSinceStart();   // start the clock used by every timestamp

    if (argc > 1 && std::strcmp(argv[1], "--real-deadlock") == 0) {
        deadlock_demo::runRealDeadlock();   // hangs on purpose
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) {
        benchmark();
        return 0;
    }

    std::cout << "Concurrent Job Processing Engine\n"
                 "C++17, std::thread / mutex / condition_variable / future / atomic\n";

    phase1();
    phase2();
    phase3();
    phase4();
    phase5();
    phase6();
    extensions();
    benchmark();

    std::cout << "\nAll phases finished.\n";
    return 0;
}
