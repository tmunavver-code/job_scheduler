#pragma once
// ---------------------------------------------------------------------------
// Jobs.hpp  --  Phase 1 (+ one job used again in Phase 6)
//
// The concrete job types. Deliberately plain CPU work: we want jobs that take
// a measurable amount of time so that the Phase 4 benchmark actually shows
// the benefit of running them in parallel.
// ---------------------------------------------------------------------------

#include "Job.hpp"
#include "Log.hpp"

#include <atomic>
#include <stdexcept>
#include <string>
#include <thread>
#include <chrono>

// -------------------------------------------------------------------------
// SumRangeJob: adds every integer from lo to hi (inclusive).
//
// Note the result type is long long. Summing 1..10,000,000 is about 5*10^13,
// which overflows a 32-bit int. This is why JobResult::value is long long and
// not int as the original assignment sketch suggested.
// -------------------------------------------------------------------------
class SumRangeJob : public Job {
public:
    SumRangeJob(long long lo, long long hi) : lo_(lo), hi_(hi) {}

    JobResult run() override {
        if (lo_ > hi_) {
            return JobResult::fail("SumRangeJob: lo is greater than hi");
        }
        long long total = 0;
        for (long long i = lo_; i <= hi_; ++i) {
            total += i;
        }
        return JobResult::ok("summed " + std::to_string(lo_) + ".." +
                                 std::to_string(hi_),
                             total);
    }

    std::string name() const override {
        return "SumRangeJob[" + std::to_string(lo_) + "," +
               std::to_string(hi_) + "]";
    }

private:
    long long lo_;
    long long hi_;
};

// -------------------------------------------------------------------------
// PrimeCountJob: counts the primes in [lo, hi] by trial division.
//
// Trial division is intentionally not the clever algorithm. We want something
// that burns CPU in a predictable way, because that is what makes a thread
// pool look good. A sieve would be memory-bound and much less interesting for
// a concurrency exercise.
// -------------------------------------------------------------------------
class PrimeCountJob : public Job {
public:
    PrimeCountJob(long long lo, long long hi) : lo_(lo), hi_(hi) {}

    JobResult run() override {
        long long count = 0;
        for (long long n = lo_; n <= hi_; ++n) {
            if (isPrime(n)) {
                ++count;
            }
        }
        return JobResult::ok("primes in " + std::to_string(lo_) + ".." +
                                 std::to_string(hi_),
                             count);
    }

    std::string name() const override {
        return "PrimeCountJob[" + std::to_string(lo_) + "," +
               std::to_string(hi_) + "]";
    }

private:
    static bool isPrime(long long n) {
        if (n < 2)      return false;
        if (n % 2 == 0) return n == 2;
        for (long long d = 3; d * d <= n; d += 2) {
            if (n % d == 0) return false;
        }
        return true;
    }

    long long lo_;
    long long hi_;
};

// -------------------------------------------------------------------------
// FailingJob: always throws.
//
// This exists to prove that one bad job does not take down a worker thread.
// If an exception escaped the worker loop, std::terminate would kill the whole
// process -- so every place that calls run() has to catch. This job is how we
// test that.
// -------------------------------------------------------------------------
class FailingJob : public Job {
public:
    explicit FailingJob(std::string why = "job failed on purpose")
        : why_(std::move(why)) {}

    JobResult run() override {
        throw std::runtime_error(why_);
    }

    std::string name() const override { return "FailingJob"; }

private:
    std::string why_;
};

// -------------------------------------------------------------------------
// CancellableCountJob  --  used by Phase 6.
//
// A long job that checks a shared stop flag every so often and gives up early
// if someone asked it to. This is cooperative cancellation: there is no safe
// way to forcibly kill a running thread in C++, so the job has to volunteer.
//
// The flag is a reference to the thread pool's stopRequested flag, which
// ThreadPool::shutdown() sets.
// Reading an atomic needs no mutex, which is exactly what we want in a tight
// loop -- taking a lock on every iteration would dominate the runtime.
// -------------------------------------------------------------------------
class CancellableCountJob : public Job {
public:
    CancellableCountJob(int id, int ticks, const std::atomic<bool>& stopFlag)
        : id_(id), ticks_(ticks), stop_(stopFlag) {}

    JobResult run() override {
        for (int i = 0; i < ticks_; ++i) {
            // Check the flag between chunks of work, not inside the inner
            // loop -- checking too often is wasted work, checking too rarely
            // makes shutdown feel slow. Once per 20ms chunk is a fine balance.
            if (stop_.load(std::memory_order_relaxed)) {
                std::string why = "job " + std::to_string(id_) +
                                  " cancelled after " + std::to_string(i) +
                                  "/" + std::to_string(ticks_) + " ticks";
                // The assignment asks the jobs themselves to report that they
                // were cancelled. logging::tagged is safe from any thread.
                logging::tagged(why);
                return JobResult::fail(why);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return JobResult::ok("job " + std::to_string(id_) + " ran to completion",
                             ticks_);
    }

    std::string name() const override {
        return "CancellableCountJob[" + std::to_string(id_) + "]";
    }

private:
    int                      id_;
    int                      ticks_;
    const std::atomic<bool>& stop_;   // owned elsewhere; we only read it
};
