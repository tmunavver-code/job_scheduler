# ---------------------------------------------------------------------------
# Makefile for the concurrent job processing engine
#
#   make            build the main program
#   make run        build and run every phase
#   make bench      build and run only the benchmark
#   make deadlock   run the version that genuinely deadlocks (it will hang)
#   make tsan       build and run the ThreadSanitizer check (data races)
#   make asan       build and run the Address/UB sanitizer check
#   make clean      remove everything that was built
# ---------------------------------------------------------------------------

# `c++` is the portable name for the system compiler: it resolves to g++ on
# Linux and to clang++ on macOS, so the same Makefile works on both.
CXX      ?= c++
CXXSTD    = -std=gnu++17

# -Wall -Wextra is not optional in concurrent code. A surprising number of
# threading mistakes show up first as an "unused variable" or "comparison
# between signed and unsigned" warning.
WARNINGS  = -Wall -Wextra

CXXFLAGS  = $(CXXSTD) -O2 $(WARNINGS) -pthread
LDFLAGS   = -pthread

# Sanitizer builds use -O1 and -g: no optimisation would be unbearably slow,
# full -O2 makes the stack traces useless.
SANFLAGS  = $(CXXSTD) -O1 -g $(WARNINGS) -pthread

HEADERS   = Job.hpp Jobs.hpp Log.hpp SingleThreadJobEngine.hpp JobQueue.hpp \
            BlockingJobQueue.hpp BlockingTaskQueue.hpp ThreadPool.hpp \
            DeadlockDemo.hpp RaceConditionDemo.hpp

TARGET    = concurrent_jobs

.PHONY: all run bench deadlock tsan asan clean

all: $(TARGET)

$(TARGET): main.cpp $(HEADERS)
	$(CXX) $(CXXFLAGS) main.cpp -o $@ $(LDFLAGS)

run: $(TARGET)
	./$(TARGET)

bench: $(TARGET)
	./$(TARGET) --bench

deadlock: $(TARGET)
	@echo "This is expected to hang. Press Ctrl+C to stop it."
	./$(TARGET) --real-deadlock

# -fsanitize=thread finds data races: two threads touching the same memory
# without synchronisation between them. Expect roughly 10x slower execution.
tsan: sanitizer_check.cpp $(HEADERS)
	$(CXX) $(SANFLAGS) -fsanitize=thread sanitizer_check.cpp -o tsan_check $(LDFLAGS)
	./tsan_check

# -fsanitize=address,undefined finds use-after-free, buffer overflows, leaks
# and undefined behaviour. Worth running because lifetime bugs are easy to
# introduce when objects are shared between threads.
asan: sanitizer_check.cpp $(HEADERS)
	$(CXX) $(SANFLAGS) -fsanitize=address,undefined sanitizer_check.cpp -o asan_check $(LDFLAGS)
	./asan_check

clean:
	rm -f $(TARGET) tsan_check asan_check
	rm -rf *.dSYM
