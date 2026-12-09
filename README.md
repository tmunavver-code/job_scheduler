# Concurrent Job Processing Engine (C++17)

A job scheduler built in six phases, from a single-threaded executor to a
four-worker thread pool with futures, atomic metrics, priorities, timeouts,
cooperative cancellation and graceful shutdown.

Written for the LLD camp week 3 assignment
([brief](https://github.com/Vivekgupta98/lld-camp-week3-assignment)). Only the
C++ standard library is used: `std::thread`, `std::mutex`,
`std::condition_variable`, `std::future`, `std::packaged_task`, `std::atomic`.

---

## Build and run

Needs a C++17 compiler (g++ or clang++) on Linux, macOS or WSL. On macOS, run
`xcode-select --install` once if `make` cannot find a compiler.

```bash
make            # build
make run        # every phase, the extensions and the benchmark
make bench      # only the 1/2/4/8 worker benchmark
make tsan       # ThreadSanitizer: check for data races
make asan       # Address + UB sanitizer: check for memory bugs
make deadlock   # the real deadlock (hangs on purpose; Ctrl+C to stop)
make clean
```

Without make: `g++ -std=gnu++17 -O2 -pthread main.cpp -o concurrent_jobs`

`sample_output.txt` is a full recorded run: every phase, the real deadlock
hanging until it was killed, and both sanitizer runs.

---

## Files

| File | What it holds |
|---|---|
| `Job.hpp` | `JobResult` and the abstract `Job` base class |
| `Jobs.hpp` | `SumRangeJob`, `PrimeCountJob`, `FailingJob`, `CancellableCountJob` |
| `SingleThreadJobEngine.hpp` | Phase 1: runs a job on the calling thread |
| `JobQueue.hpp` | Phase 2: mutex-only queue with non-blocking `tryPop` |
| `BlockingJobQueue.hpp` | Phase 3: adds a condition variable and `shutdown()` |
| `BlockingTaskQueue.hpp` | Phase 4: the pool's queue of `std::function<void()>`, two priority levels |
| `ThreadPool.hpp` | Phases 4, 5A, 6: workers, futures, metrics, shutdown/cancellation |
| `Log.hpp` | Thread-safe logging with thread names and timestamps |
| `RaceConditionDemo.hpp` | Phase 5: the lost-update race and two fixes |
| `DeadlockDemo.hpp` | Phase 5B: the two-mutex deadlock and two fixes |
| `main.cpp` | Demos for every phase, the extensions, the benchmark |
| `sanitizer_check.cpp` | Stress tests written to run under the sanitizers |
| `sample_output.txt` | A recorded run (the assignment's optional logs) |

The class layout follows the UML hint in the assignment repository:
`ThreadPool` owns a `BlockingTaskQueue` that stores `Task`s, and the worker
loop is the one the brief sketches (`Task task = queue.pop(); if (!task) break; task();`).

---

## Assignment checklist

Every requirement in the brief, and where it is met.

| Requirement | Where |
|---|---|
| **Phase 1** `JobResult{success, message, value}`, abstract `Job` with virtual dtor and `run()` | `Job.hpp` |
| `SumRangeJob`, `PrimeCountJob`, `FailingJob` (throws `std::runtime_error`) | `Jobs.hpp` |
| `SingleThreadJobEngine::executeNow(Job&)` | `SingleThreadJobEngine.hpp` |
| Run jobs through the same `Job*` interface, print success/message/value | `main.cpp` `phase1()`: a `vector<unique_ptr<Job>>` |
| **Phase 2** `JobQueue` with `lock_guard`, `push`, `tryPop` returning `nullptr` | `JobQueue.hpp` |
| One producer pushes ~100 jobs; main polls `tryPop` and sleeps when empty | `phase2()`, reports the wasted empty polls |
| **Phase 3** `BlockingJobQueue`: `cv.wait` with a predicate, `pop` returns `nullptr` after shutdown, `shutdown()` uses `notify_all` | `BlockingJobQueue.hpp` |
| 2 producers, 1 consumer that prints each result, clean shutdown and join | `phase3()` |
| **Phase 4** `ThreadPool(n)`, templated `submit` returning a future, `shutdown()`, joining destructor | `ThreadPool.hpp` |
| Queue of `std::function<void()>`, `packaged_task` + `get_future` | `BlockingTaskQueue.hpp`, `ThreadPool::submit` |
| Submit lambdas | `phase4()` 4a |
| 4 workers, 50+ mixed jobs including failures, futures in a vector, print every result | `phase4()` 4b: 52 jobs |
| Catch exceptions propagated through a future | `phase4()` 4c |
| **Phase 5A** atomic `submitted`/`completed`, printed periodically as they rise | `ThreadPool` metrics; `phase4()` samples every 25 ms |
| **Phase 5B** two resources, A-then-B vs B-then-A, deadlock, fixed by lock order and by `scoped_lock` | `DeadlockDemo.hpp` (both fixes) |
| **Phase 6** `atomic<bool> stopRequested` set by `shutdown()`; long jobs check it and print "cancelled" | `ThreadPool::shutdown`, `CancellableCountJob`, `phase6()` |
| **Submit** source, README report, logs (concurrency, deadlock, shutdown + metrics) | this repo, this file, `sample_output.txt` |
| **Tips** logging with thread identity; asserts on invariants (no negative counts) | `Log.hpp`; `sanitizer_check.cpp` |
| **Extension** priority jobs | `BlockingTaskQueue` high/normal; `extensions()` |
| **Extension** timeout API with `future.wait_for` | `extensions()` |
| **Extension** client threads with the pool as server | `extensions()` |
| **Extension** timing at 1, 2, 4, 8 threads vs single-threaded | `benchmark()` |

All phases and all four optional extensions are complete.

---

## The phases

### Phase 1: jobs and a single-threaded engine

`JobResult` carries a success flag, a message and a value. `Job` is an abstract
base class with a virtual destructor and a pure virtual `run()`.
`SingleThreadJobEngine::executeNow` runs a job immediately and turns any
exception into a failed `JobResult`, so callers never need a try/catch. This is
the baseline the benchmark compares against.

### Phase 2: a shared queue with a mutex

`JobQueue` guards a `std::queue` with one `std::mutex` via `lock_guard`;
`tryPop` returns `nullptr` instead of blocking. One producer pushes 100 jobs
while the main thread drains the queue. Since `tryPop` cannot wait, the
consumer must poll (check, sleep 1 ms, check again), and the demo reports how
many polls found nothing: wasted CPU, the problem Phase 3 removes.

### Phase 3: a blocking queue with a condition variable

`BlockingJobQueue` adds a `std::condition_variable` and a blocking `pop()`. An
idle consumer sleeps instead of spinning, and is woken the moment a job is
pushed. Two producers push at a steady pace; the log shows each push followed by
the consumer waking to handle it.

- **`pop()` returns `nullptr` only when the queue is shut down AND empty**, so
  shutdown drains the backlog rather than discarding it.
- **`push()` returns `false` after shutdown** instead of silently dropping work.

### Phase 4: thread pool with futures

`ThreadPool` holds N workers sharing one `BlockingTaskQueue`. `submit` accepts
any no-argument callable, wraps it in a `std::packaged_task`, hands back its
`std::future`, and pushes a type-erased `std::function<void()>` onto the queue.
`submitJob` is a convenience on top that takes a `Job` and always returns a
`JobResult`, never an exception.

The demo has three parts: eight lambdas on four workers with timestamped start
and finish lines (four start together on four different workers); 52 mixed jobs
with every result printed; and a throwing lambda whose exception travels through
the future and is caught on the main thread.

The most important property of the pool: the queue's mutex is released
**before** the task runs. Holding it while running would serialise every
worker.

### Phase 5A: atomic metrics

`submitted`, `completed` and `failed` are `std::atomic<long long>`. They are
read with no lock, so a monitor never blocks a worker; `phase4()` prints them
every 25 ms while the pool works. Two details matter (see "Bugs found" below):
the completion is counted from *inside* the task, and `inFlight()` reads
`completed` before `submitted`.

### Phase 5B: race condition and deadlock

**The race.** Four threads increment a shared counter 200,000 times each.
Expected 800,000; a typical run gives about 600,000, losing roughly a quarter
of the increments, because `++counter` is a load, an add and a store that two
threads can interleave. The same loop is then fixed with a mutex and with an
atomic and both are timed; the atomic is several times faster. The unsafe
counter is `volatile` only so the optimiser cannot collapse the loop and hide
the bug. `volatile` is **not** a fix, and the wrong answer it still gives
proves it.

**The deadlock.** Two accounts (the brief's two `Resource`s), each with its own
mutex. `transfer(1 -> 2)` locks A then B; `transfer(2 -> 1)` locks B then A.
Run together, each thread takes its first lock and waits forever for the other.
Two fixes:

1. `std::scoped_lock(a, b)` locks both at once with a deadlock-avoidance
   algorithm.
2. **Consistent lock ordering**: always lock the lower account id first.
   This is the fix to use when the locks are taken in different functions.

`make run` uses a `std::timed_mutex` variant that detects the deadlock,
reports it and recovers, so the run continues. `make deadlock` is the genuine
hang.

### Phase 6: graceful shutdown and cancellation

`shutdown()` sets `stopRequested`, closes the queue, and joins every worker. It
is idempotent, safe to call from several threads, and called by the
destructor; a still-joinable `std::thread` being destroyed calls
`std::terminate`. Submitting after shutdown throws, because a caller waiting on
a future nobody will fill would hang forever.

Cancellation is **cooperative**. `CancellableCountJob` checks the flag between
20 ms chunks of work and returns early, printing that it was cancelled. In the
demo, 4 short jobs finish and 4 long ones are cancelled when `shutdown()` is
called at 400 ms. Nothing is killed: C++ has no safe way to abort a thread
that may be holding a lock.

### Extensions

- **Priority jobs.** `BlockingTaskQueue` keeps a high and a normal queue and
  always serves high first. With one busy worker, a high job submitted last
  runs before three normal jobs submitted earlier.
- **Timeout API.** `future.wait_for(100ms)` returns `timeout` or `ready`, so a
  caller can do other work instead of blocking forever in `get()`.
- **Clients and a server.** Three client threads submit to one shared pool at
  the same time and each waits only for its own results.

---

## Benchmark

`make bench`: 64 identical CPU-bound jobs (counting primes below 300,000) on
pools of 1, 2, 4 and 8 workers. Each configuration is timed as the best of 3
runs after one warm-up run.

| Machine | 1 worker (reference) | 2 workers | 4 workers | 8 workers | Plain loop, no pool |
|---|---|---|---|---|---|
| 4 hardware threads (g++ 11) | 229 ms | 1.96x | **3.58x** | 3.52x | 271 ms |
| 2 hardware threads (g++ 13) | 1437 ms | 1.96x | 1.98x | 2.02x | 1452 ms |

How it is measured, and why:

- **Speedup = time with 1 worker / time with N workers.** Both sides run
  exactly the same code path (queue, future, virtual call), so the ratio
  measures the threads and nothing else.
- **The plain loop is shown for reference only.** It is a differently
  compiled program: the compiler can see the exact job type and inline it.
  With g++ 11 it came out 18% *slower* than the 1-worker pool; with g++ 13
  they tie. That gap is code generation, not the cost of the pool.
- **Warm-up, then best of 3**, because other activity on the machine can only
  make a run slower, never faster.

Reading the numbers: speedup tracks the core count and then flattens (8
workers on 4 cores does not beat 4), and these jobs are pure CPU with no shared
state, the best case. Jobs that contend on a lock scale far worse (Amdahl's
law). Run it on your own machine and quote what it prints.

---

## Verifying it, not just running it

A concurrent program that printed the right answer once has not been shown to
be correct. `sanitizer_check.cpp` stress-tests every data structure:

- 4 producers / 3 consumers on `JobQueue`, `BlockingJobQueue` and
  `BlockingTaskQueue` (two priorities), checking every accepted item runs
  exactly once
- 3 threads submitting to one pool while a monitor reads the counters
  continuously and asserts `inFlight() >= 0` on every read
- 5 rounds of shutdown in the middle of cancellable jobs, plus `wait_for` and
  priority submits
- 200 throwing jobs; 25 pools created and destroyed

`make tsan`: zero race warnings. `make asan`: 10 of 10 runs clean.

### Bugs found while building it

**1. The completion counter ran late.** `completed` was first incremented in
the worker loop after `task()` returned. But a future becomes ready *inside*
`task()`, so a caller holding all 60 results could still read
`completed = 59`. Not a data race (TSan saw nothing); it surfaced as an
intermittent assertion failure. Re-created afterwards and measured over 2,000
rounds of 200 jobs: the counter lagged in about 1 round in 60 in a normal build
(31 and 33 of 2,000) and about 1 in 4 under AddressSanitizer (523 of 2,000),
which slows each worker down just after it hands over the result. Fixed with
the `CompletionCounter`
RAII guard, which counts from inside the task: a function's locals are
destroyed before its return value reaches the `packaged_task`. Same test after
the fix: 0 of 2,000.

**2. `inFlight()` could go negative.** It was `submitted() - completed()`, and
C++ does not fix which side of `-` is evaluated first. If `submitted` is read
first, tasks can be submitted *and* completed before `completed` is read. A
5-million-read experiment reading in that order saw a negative value 1,072 and
2,611 times in two runs; reading `completed` first (with `acquire`, paired with
`release` on the increment) gave 0. The monitor in `sanitizer_check.cpp` now
asserts it on every read.

**3. Two threads printing at once.** The deadlock demo first used `std::cout`
from both threads and the lines came out spliced together mid-word. All
cross-thread printing now goes through `Log.hpp`, which prints each whole line
under one mutex.

**4. A benchmark that was too good.** The first benchmark divided the plain
single-threaded loop's time by the pool's, and on a 4-core machine reported
**4.3x** for 4 workers, which is more than the number of cores. That is the
signal to distrust the measurement. The plain loop and the pool were running
differently compiled code for the same job, and the 1-worker pool alone was
already 1.19x faster than the loop. Measuring against the 1-worker pool (same
code on both sides), with a warm-up and best of 3, gives a steady **3.5-3.6x**.

Sanitizers catch unsynchronised access, not every wrong answer. Bugs 1 and 2
were found by asserting invariants, and an assertion that fails one run in 60
is a bug, not noise.

---

## Design choices and deviations from the brief

- **`JobResult::value` is `long long`, not `int`.** Summing 1..10,000,000 is
  about 5x10^13 and overflows a 32-bit int.
- **`submit` takes the callable by value** (`Fn fn`) rather than `F&&`. Same
  behaviour for lambdas, simpler to read; callers can `std::move` into it.
- **`submitJob` exists alongside `submit`** so Job-based callers always get a
  `JobResult` and never an exception; the raw `submit` lets exceptions travel
  through the future (both shown in Phase 4).
- **Completions are counted inside the task**, not after it in the worker
  loop as the brief suggests; see bug 1.
- **The deadlock uses bank accounts** instead of a generic `Resource`; the
  conserved total gives a built-in correctness check.
- **The default run uses a non-hanging deadlock variant**; the real one is
  `make deadlock`.
- **`stopped_` flags are plain `bool`s guarded by their queue's mutex**, not
  atomics: the mutex already provides the safety.

## Known limitations

- **Fixed-size pool**: no growing or shrinking under load.
- **One shared queue, one mutex**: with very many very short tasks the mutex
  becomes the bottleneck. The usual fix is per-worker queues with work
  stealing, out of scope here.
- **Priority can starve**: a steady stream of high-priority jobs means normal
  jobs never run. Aging (promoting jobs that have waited too long) would fix it.
- **Cancellation is cooperative**: a job that never checks the flag runs to
  completion and `shutdown()` waits for it.
- **`shutdown()` must not be called from inside a task** on the same pool: a
  worker cannot join itself.
- **`inFlight()` is a snapshot**, never negative but possibly slightly stale.
- **Not tested on Windows/MSVC**; nothing used is platform-specific, but the
  Makefile assumes a Unix toolchain.
