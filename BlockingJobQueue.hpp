#pragma once
// ---------------------------------------------------------------------------
// BlockingJobQueue.hpp  --  Phase 3
//
// The same queue as Phase 2 but with a condition variable, so a consumer can
// *sleep* until work arrives instead of polling for it.
//
// How a condition variable works, in short:
//
//   cv_.wait(lock, predicate)
//       - checks the predicate while holding the lock
//       - if false: unlocks the mutex and puts the thread to sleep
//       - when woken: re-locks the mutex and checks the predicate again
//       - returns only when the predicate is true, with the lock held
//
//   cv_.notify_one() / notify_all()
//       - wakes one / all sleeping threads so they can re-check
//
// Two rules that beginners trip over, and the reasons for them:
//
//   1. Always wait with a predicate. A thread can wake up without anyone
//      notifying it (a "spurious wakeup"), and a notification can also arrive
//      before you started waiting. The predicate form re-checks the real
//      condition, so both cases are handled for free.
//
//   2. Change the shared state while holding the mutex, then notify. If you
//      notify first, the woken thread can check the predicate before the state
//      is actually updated, find it false, and go back to sleep -- and nobody
//      will wake it again. That is a lost wakeup.
// ---------------------------------------------------------------------------

#include "Job.hpp"

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <queue>
#include <utility>

class BlockingJobQueue {
public:
    // Returns false if the queue is already shutting down, in which case the
    // job is rejected rather than silently dropped. Giving the caller an answer
    // is better than pretending the push worked.
    bool push(std::unique_ptr<Job> job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (shuttingDown_) {
                return false;
            }
            queue_.push(std::move(job));
        }   // <-- the lock is released here, BEFORE notifying

        // Notifying outside the lock is a small optimisation: if we notified
        // while still holding the mutex, the woken thread would immediately
        // block trying to acquire it. Correct either way, just slightly faster
        // this way.
        notEmpty_.notify_one();
        return true;
    }

    // Blocks until a job is available, or until the queue is shut down AND
    // drained -- in which case it returns nullptr to mean "no more work ever".
    //
    // nullptr is the consumer's signal to exit its loop. Without it, a worker
    // would wait forever and the program could never join its threads.
    std::unique_ptr<Job> pop() {
        std::unique_lock<std::mutex> lock(mutex_);

        // unique_lock (not lock_guard) because the condition variable needs to
        // unlock and relock the mutex while we sleep, and only unique_lock
        // exposes that ability.
        notEmpty_.wait(lock, [this] {
            return !queue_.empty() || shuttingDown_;
        });

        // We get here with the lock held and the predicate true. Two cases:
        if (queue_.empty()) {
            // Shutting down and nothing left -> tell the caller to stop.
            return nullptr;
        }

        // Note the ordering choice: we check the queue BEFORE the shutdown
        // flag, so jobs already in the queue when shutdown() was called still
        // get processed. That is "drain on shutdown". If you wanted
        // "drop everything immediately" you would test shuttingDown_ first.
        std::unique_ptr<Job> job = std::move(queue_.front());
        queue_.pop();
        return job;
    }

    // Tell every waiting consumer that no more work is coming.
    //
    // notify_all, not notify_one: there may be several workers asleep and all
    // of them need to wake up and see the flag, otherwise the ones we did not
    // notify would wait forever and never be joinable.
    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            shuttingDown_ = true;
        }
        notEmpty_.notify_all();
    }

    bool isShuttingDown() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return shuttingDown_;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

private:
    std::queue<std::unique_ptr<Job>> queue_;
    mutable std::mutex               mutex_;
    std::condition_variable          notEmpty_;
    bool                             shuttingDown_ = false;

    // shuttingDown_ is a plain bool, not an atomic, on purpose: it is only
    // ever read and written while mutex_ is held, so the mutex already gives
    // us the thread safety. Making it atomic as well would be redundant and
    // would wrongly suggest it can be read without the lock.
};
