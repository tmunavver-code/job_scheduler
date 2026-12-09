#pragma once
// ---------------------------------------------------------------------------
// Job.hpp  --  Phase 1
//
// The two most basic building blocks of the whole project:
//
//   JobResult : a plain data holder describing how a job went.
//   Job       : the abstract base class every concrete job inherits from.
//
// Keeping these in their own header means every other file (queues, thread
// pool, main) only needs to know about "a Job" and never about the details of
// what a particular job actually computes.
// ---------------------------------------------------------------------------

#include <string>
#include <utility>

// A simple value type returned by every job.
//
// Why a struct and not exceptions everywhere?
// Because a job runs on a *worker thread*. An exception thrown there cannot
// simply travel back to the caller, so we convert problems into data that can
// be copied around safely. (Phase 4 shows how std::future can carry an
// exception too, but having an explicit result type keeps the model simple.)
struct JobResult {
    bool        success = false;  // did the job finish what it set out to do?
    std::string message;          // human readable description / error text
    long long   value   = 0;      // the actual answer, when there is one

    // Two small named constructors. They read better at call sites than
    // JobResult{true, "...", 42} and they document intent.
    static JobResult ok(std::string msg, long long val) {
        JobResult r;
        r.success = true;
        r.message = std::move(msg);
        r.value   = val;
        return r;
    }

    static JobResult fail(std::string msg) {
        JobResult r;
        r.success = false;
        r.message = std::move(msg);
        r.value   = 0;
        return r;
    }
};

// The job interface.
//
// Anything that can be scheduled implements run(). The engine, the queues and
// the thread pool all work purely through this interface, which is what lets
// us swap in new job types later without touching any scheduling code.
class Job {
public:
    // A virtual destructor is mandatory here. We always own jobs through a
    // base-class pointer (std::unique_ptr<Job>), and without `virtual` the
    // derived class destructor would never run -> leaked members.
    virtual ~Job() = default;

    // The work itself. Implementations are free to throw; whoever calls run()
    // is responsible for catching (see SingleThreadJobEngine and ThreadPool).
    virtual JobResult run() = 0;

    // Purely for readable log output.
    virtual std::string name() const = 0;
};
