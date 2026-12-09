#pragma once
// ---------------------------------------------------------------------------
// BlockingTaskQueue.hpp  --  Phase 4 (plus the "priority jobs" extension)
//
// The queue the thread pool uses. It is the same pattern as BlockingJobQueue
// from Phase 3 -- mutex + condition variable + stopped flag -- with two
// differences:
//
//   1. It stores generic Tasks (std::function<void()>) instead of Job
//      pointers. That is what lets ThreadPool::submit accept ANY callable --
//      a Job, a lambda, a free function -- because they all get wrapped into
//      one uniform shape: "something I can call with no arguments".
//
//   2. It has two internal queues, high and normal, which gives two priority
//      levels. pop() always serves the high queue first. This is the simplest
//      priority scheme there is, and it is how many real systems do it: no
//      comparator, no heap, just "check the urgent pile first".
//
// This class matches the BlockingTaskQueue box in the assignment's UML hint.
// ---------------------------------------------------------------------------

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <utility>

// "A unit of work with no arguments and no return value."
// Return values travel separately, through a std::future (see ThreadPool).
using Task = std::function<void()>;

enum class Priority { Normal, High };

class BlockingTaskQueue {
public:
    // Returns false (and drops nothing) if the queue has been shut down, so
    // the caller can refuse the work loudly instead of losing it.
    bool push(Task task, Priority priority = Priority::Normal) {
        // An empty Task is our "shut down" signal from pop(). Letting a caller
        // push one would make a worker think the pool was closing.
        if (!task) {
            throw std::invalid_argument("BlockingTaskQueue: cannot push an empty task");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopped_) {
                return false;
            }
            if (priority == Priority::High) {
                high_.push(std::move(task));
            } else {
                normal_.push(std::move(task));
            }
        }                       // unlock first...
        cv_.notify_one();       // ...then wake one sleeping worker
        return true;
    }

    // Blocks until there is a task, then returns it.
    //
    // Once the queue is shut down AND both piles are empty, returns an EMPTY
    // Task. An empty std::function converts to `false`, so the worker loop can
    // be written exactly as the assignment sketches it:
    //
    //      Task task = queue.pop();
    //      if (!task) break;
    //      task();
    //
    // Important: the mutex is released when this function returns, so the
    // worker runs the task WITHOUT holding the lock. If the lock were held
    // while running, only one worker could ever be busy at a time.
    Task pop() {
        std::unique_lock<std::mutex> lock(mutex_);

        cv_.wait(lock, [this] {
            return !high_.empty() || !normal_.empty() || stopped_;
        });

        // Serve the high-priority pile first, then the normal one. Checking
        // the piles BEFORE the stopped flag means shutdown drains whatever is
        // already queued instead of throwing it away.
        if (!high_.empty()) {
            Task task = std::move(high_.front());
            high_.pop();
            return task;
        }
        if (!normal_.empty()) {
            Task task = std::move(normal_.front());
            normal_.pop();
            return task;
        }

        return Task{};   // stopped and drained: "no more work, ever"
    }

    // Stop accepting work and wake EVERY sleeping worker so each one can see
    // the flag and exit. notify_one here would leave the others asleep
    // forever, and the pool could never join them.
    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopped_ = true;
        }
        cv_.notify_all();
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return high_.size() + normal_.size();
    }

private:
    std::queue<Task>        high_;
    std::queue<Task>        normal_;
    mutable std::mutex      mutex_;
    std::condition_variable cv_;
    bool                    stopped_ = false;   // guarded by mutex_
};
