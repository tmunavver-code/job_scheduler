#pragma once
// ---------------------------------------------------------------------------
// Log.hpp  --  thread-safe logging with thread names and timestamps
//
// The assignment's tips suggest logging with thread IDs, and its optional
// submission asks for logs that *show* concurrent execution. This file is the
// small helper that makes those logs readable and safe.
//
// Why printing needs a lock
// -------------------------
// std::cout is one object shared by every thread. If two threads write to it
// at the same time, their characters can interleave in the middle of a line:
//
//      [worker 1] st[worker 2] started job 4
//      arted job 3
//
// So every line is printed while holding one mutex. Each line comes out
// whole; only the ORDER of lines from different threads varies between runs.
// ---------------------------------------------------------------------------

#include <chrono>
#include <iostream>
#include <mutex>
#include <string>

namespace logging {

// One mutex for all console output.
//
// A `static` local variable is created the first time the function runs, and
// C++11 guarantees that creation is thread-safe even if several threads call
// this at the same moment. That makes this a simple, safe way to have a single
// shared object without a global variable defined in a .cpp file.
inline std::mutex& coutMutex() {
    static std::mutex m;
    return m;
}

// A human-readable name for the current thread: "main", "worker 2",
// "producer 1"...
//
// `thread_local` means every thread gets its OWN copy of this string. When a
// worker sets its name to "worker 2", only that worker's copy changes, so no
// lock is needed -- no other thread can ever see or touch it.
//
// std::this_thread::get_id() would also work (the assignment suggests it),
// but it prints long numbers like 140582559147712, which makes a log much
// harder to read than "worker 2".
inline std::string& threadName() {
    thread_local std::string name = "main";
    return name;
}

// Milliseconds since the first call. Call it once at the start of main() so
// that every timestamp counts from program start.
inline long long msSinceStart() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
        .count();
}

// Print one whole line, safely, from any thread.
inline void line(const std::string& text) {
    std::lock_guard<std::mutex> lock(coutMutex());
    std::cout << text << '\n';
}

// Print one line tagged with a timestamp and the calling thread's name:
//      "  [  12 ms] [worker 2] started job 3"
inline void tagged(const std::string& text) {
    std::string ms = std::to_string(msSinceStart());
    while (ms.size() < 4) ms = " " + ms;   // right-align so columns line up
    line("    [" + ms + " ms] [" + threadName() + "] " + text);
}

}  // namespace logging
