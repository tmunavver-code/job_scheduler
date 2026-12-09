#pragma once
// ---------------------------------------------------------------------------
// DeadlockDemo.hpp  --  Phase 5B
//
// The classic two-mutex deadlock, and two ways to fix it.
//
// The scenario: two bank accounts, each with its own mutex. Transferring money
// means locking both -- the source to debit it, the destination to credit it.
// The buggy version locks them in the order the arguments happen to arrive:
//
//      Thread A: transfer(acc1 -> acc2)   locks acc1, then wants acc2
//      Thread B: transfer(acc2 -> acc1)   locks acc2, then wants acc1
//
// If both get their first lock before either gets its second, each is waiting
// for a mutex the other is holding. Neither will ever let go. That is a
// deadlock, and nothing in the language or the OS will rescue the program --
// it simply stops making progress and has to be killed.
//
// Two standard fixes, both shown below:
//
//   1. std::scoped_lock -- takes several mutexes at once using an internal
//      algorithm that backs off and retries rather than holding one while
//      waiting for another. One line, no thinking required. Preferred.
//
//   2. A consistent global lock order -- always lock the lower account id
//      first, whichever direction the money is moving. Works even when the
//      locks are taken in different functions far apart in the code, where
//      scoped_lock is not an option.
//
// Mapping to the assignment
// -------------------------
// The brief calls the two resources `Resource {name, mutex}` and the two
// thread functions processAB / processBA. Here they are bank accounts and a
// transfer in each direction: transfer(1 -> 2) locks A then B, transfer(2 -> 1)
// locks B then A. Same bug, but money gives a built-in correctness check --
// the total across both accounts must never change.
//
// Running this safely
// -------------------
// A demo that really deadlocks hangs forever, which is awkward inside a
// program meant to run start to finish. So there are two versions:
//
//   runDeadlockProne()  - uses std::timed_mutex and gives up after a timeout,
//                         so it *detects and reports* the deadlock condition
//                         and then recovers. This is what main() runs.
//   runRealDeadlock()   - the genuine article, which hangs. Opt in with
//                         ./concurrent_jobs --real-deadlock when you want to
//                         see it (and screenshot it) for yourself.
// ---------------------------------------------------------------------------

#include "Log.hpp"

#include <chrono>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace deadlock_demo {

// ---------------------------------------------------------------------------
// Account using timed_mutex, so we can demonstrate the deadlock *condition*
// without the program actually hanging.
// ---------------------------------------------------------------------------
struct TimedAccount {
    int              id;
    long long        balance;
    std::timed_mutex mutex;

    TimedAccount(int accountId, long long startBalance)
        : id(accountId), balance(startBalance) {}
};

// The buggy transfer: locks in argument order.
//
// try_lock_for is standing in for a plain lock() here. With a real mutex this
// function would block forever on the second lock; with the timeout we get to
// observe that it could not acquire it, print that fact, and release the first
// lock so the program can continue.
inline bool buggyTransfer(TimedAccount& from, TimedAccount& to, long long amount) {
    using namespace std::chrono_literals;

    // Step 1: lock the source account.
    std::unique_lock<std::timed_mutex> lockFrom(from.mutex);

    // Sleep to widen the window where we hold one lock and not the other.
    // Without this the deadlock would still be possible but would only show up
    // occasionally -- real race conditions are usually this timing-dependent,
    // which is exactly what makes them hard to reproduce and hard to debug.
    std::this_thread::sleep_for(100ms);

    // Step 2: try to lock the destination. This is where the deadlock lives.
    std::unique_lock<std::timed_mutex> lockTo(to.mutex, std::defer_lock);
    if (!lockTo.try_lock_for(500ms)) {
        // logging::tagged, not std::cout: two threads printing at once would
        // otherwise interleave their characters mid-line (see Log.hpp).
        logging::tagged("holds account " + std::to_string(from.id) +
                        ", could NOT get account " + std::to_string(to.id) +
                        " -> this is the deadlock");
        return false;
    }

    from.balance -= amount;
    to.balance   += amount;
    logging::tagged("transferred " + std::to_string(amount) + " from " +
                    std::to_string(from.id) + " to " + std::to_string(to.id));
    return true;
}

// ---------------------------------------------------------------------------
// Account using a plain mutex, for the fixed versions.
// ---------------------------------------------------------------------------
struct Account {
    int        id;
    long long  balance;
    std::mutex mutex;

    Account(int accountId, long long startBalance)
        : id(accountId), balance(startBalance) {}
};

// Fix 1: std::scoped_lock takes both mutexes together.
//
// It never ends up holding one while blocking on the other, so there is no
// window for a cycle to form. Note it is also RAII -- both mutexes are
// released at the end of the scope even if something throws in between.
inline void safeTransferScopedLock(Account& from, Account& to, long long amount) {
    using namespace std::chrono_literals;

    std::scoped_lock lock(from.mutex, to.mutex);   // C++17; both at once

    std::this_thread::sleep_for(100ms);            // same delay as the buggy one

    from.balance -= amount;
    to.balance   += amount;
}

// Fix 2: impose a consistent order on the locks.
//
// Both threads now always take the lower account id first, so whichever
// direction the transfer goes, nobody can be holding lock 2 while waiting for
// lock 1. The cycle is impossible by construction.
//
// This is the fix to reach for when the two locks are acquired in different
// functions and you cannot simply wrap them in one scoped_lock.
inline void safeTransferLockOrdering(Account& from, Account& to, long long amount) {
    using namespace std::chrono_literals;

    Account* first  = &from;
    Account* second = &to;
    if (second->id < first->id) {
        std::swap(first, second);
    }

    std::lock_guard<std::mutex> lock1(first->mutex);
    std::this_thread::sleep_for(100ms);
    std::lock_guard<std::mutex> lock2(second->mutex);

    from.balance -= amount;
    to.balance   += amount;
}

// ---------------------------------------------------------------------------
// The demos themselves.
// ---------------------------------------------------------------------------

// Shows the deadlock condition occurring, then recovers.
inline void runDeadlockProne() {
    TimedAccount a(1, 1000);
    TimedAccount b(2, 1000);

    std::cout << "  running two transfers in OPPOSITE directions "
                 "with argument-order locking:\n";

    std::thread t1([&] {                       // locks 1 then 2
        logging::threadName() = "thread A";
        buggyTransfer(a, b, 100);
    });
    std::thread t2([&] {                       // locks 2 then 1
        logging::threadName() = "thread B";
        buggyTransfer(b, a, 100);
    });

    t1.join();
    t2.join();

    std::cout << "  balances afterwards: account 1 = " << a.balance
              << ", account 2 = " << b.balance
              << "  (at least one transfer was abandoned)\n";
}

// Both fixes, run with the same opposing-direction pattern that broke above.
inline void runDeadlockFixed() {
    {
        Account a(1, 1000);
        Account b(2, 1000);

        std::cout << "  fix 1 - std::scoped_lock:\n";
        std::thread t1([&] { safeTransferScopedLock(a, b, 100); });
        std::thread t2([&] { safeTransferScopedLock(b, a, 100); });
        t1.join();
        t2.join();
        std::cout << "    both transfers completed. account 1 = " << a.balance
                  << ", account 2 = " << b.balance << "\n";
    }
    {
        Account a(1, 1000);
        Account b(2, 1000);

        std::cout << "  fix 2 - consistent lock ordering (lowest id first):\n";
        std::thread t1([&] { safeTransferLockOrdering(a, b, 100); });
        std::thread t2([&] { safeTransferLockOrdering(b, a, 100); });
        t1.join();
        t2.join();
        std::cout << "    both transfers completed. account 1 = " << a.balance
                  << ", account 2 = " << b.balance << "\n";
    }

    // Totals are unchanged in both cases: 100 left account 1 and 100 came back
    // from account 2, so each ends at 1000. Money is conserved, which is the
    // real test -- a race condition here would show up as the sum of the two
    // balances drifting away from 2000.
}

// The honest, hanging version. Opt in from the command line.
inline void runRealDeadlock() {
    using namespace std::chrono_literals;

    struct PlainAccount {
        int        id;
        long long  balance;
        std::mutex mutex;
        PlainAccount(int i, long long b) : id(i), balance(b) {}
    };

    static PlainAccount a(1, 1000);
    static PlainAccount b(2, 1000);

    auto transfer = [](PlainAccount& from, PlainAccount& to, long long amount) {
        std::lock_guard<std::mutex> lockFrom(from.mutex);
        std::this_thread::sleep_for(100ms);
        std::lock_guard<std::mutex> lockTo(to.mutex);   // blocks forever
        from.balance -= amount;
        to.balance   += amount;
    };

    std::cout << "Starting two transfers that lock in opposite orders.\n"
                 "The program is expected to hang here -- press Ctrl+C.\n"
                 "(Run it under a debugger and look at both thread backtraces:\n"
                 " each one is parked inside a lock on a mutex the other owns.)\n"
              << std::flush;

    std::thread t1([&] { transfer(a, b, 100); });
    std::thread t2([&] { transfer(b, a, 100); });

    t1.join();   // never returns
    t2.join();

    std::cout << "If you ever see this line, the deadlock did not happen.\n";
}

}  // namespace deadlock_demo
