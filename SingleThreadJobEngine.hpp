#pragma once
// ---------------------------------------------------------------------------
// SingleThreadJobEngine.hpp  --  Phase 1
//
// The simplest possible engine: it runs a job immediately, on whichever thread
// called it. No queue, no workers, no locks.
//
// This is the baseline. Everything the later phases add -- queues, worker
// threads, futures -- only exists to improve on what this class does. It is
// also what the Phase 4 benchmark measures against.
// ---------------------------------------------------------------------------

#include "Job.hpp"

#include <exception>
#include <string>

class SingleThreadJobEngine {
public:
    // Run the job right now and hand back its result.
    //
    // The try/catch is the important part. A job is allowed to throw, but the
    // engine promises its caller a JobResult, never an exception. So we turn
    // the exception into a failed result at the boundary.
    JobResult executeNow(Job& job) {
        try {
            return job.run();
        } catch (const std::exception& e) {
            return JobResult::fail(job.name() + " threw: " + e.what());
        } catch (...) {
            // Jobs could in principle throw something not derived from
            // std::exception. Catching (...) means the engine never lets an
            // unknown exception escape and crash the program.
            return JobResult::fail(job.name() + " threw an unknown exception");
        }
    }

    // Counting how many jobs went through is useful for the demo output.
    // No synchronisation needed: by definition only one thread uses this class.
    long long executed()  const { return executed_; }
    long long failed()    const { return failed_; }

    // Same as executeNow but also keeps the tally up to date.
    JobResult executeAndCount(Job& job) {
        JobResult r = executeNow(job);
        ++executed_;
        if (!r.success) ++failed_;
        return r;
    }

private:
    long long executed_ = 0;
    long long failed_   = 0;
};
