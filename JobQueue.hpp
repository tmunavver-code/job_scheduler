#pragma once
// ---------------------------------------------------------------------------
// JobQueue.hpp  --  Phase 2
//
// A thread-safe queue built with nothing but a mutex.
//
// This is the "first attempt" version and it has a real flaw, which is the
// whole point of the phase: a consumer that finds the queue empty has no way
// to wait for work. It has to poll -- check, sleep, check again. That wastes
// CPU when the queue is empty and adds latency when a job arrives just after
// a check. Phase 3 fixes exactly this with a condition variable.
// ---------------------------------------------------------------------------

#include "Job.hpp"

#include <cstddef>
#include <memory>
#include <mutex>
#include <queue>
#include <utility>

class JobQueue {
public:
    // Hand a job over to the queue. We take a unique_ptr by value, so calling
    // code must std::move into it -- which makes the transfer of ownership
    // visible at the call site instead of hidden.
    void push(std::unique_ptr<Job> job) {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push(std::move(job));
        // lock_guard releases the mutex here, at the end of the scope, even if
        // something throws. This is RAII and it is why you almost never call
        // mutex_.lock() / mutex_.unlock() by hand.
    }

    // Take a job if one is available; return nullptr immediately if not.
    //
    // "try" in the name is a promise to the caller: this never blocks. The
    // caller has to decide what to do with an empty result.
    std::unique_ptr<Job> tryPop() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) {
            return nullptr;
        }
        std::unique_ptr<Job> job = std::move(queue_.front());
        queue_.pop();
        return job;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

    bool empty() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.empty();
    }

private:
    std::queue<std::unique_ptr<Job>> queue_;

    // `mutable` so that size() and empty() can stay const while still locking.
    // Locking a mutex modifies it, but it does not modify the queue's logical
    // contents, so const is still the honest signature here.
    mutable std::mutex mutex_;
};
