#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

// ============================================================
// Queue selection via -D at compile time
// ============================================================
#if defined(USE_MUTEX_QUEUE)

struct BenchQueue {
  std::mutex m_;
  std::queue<int> q_;
  void init() {}
  void enqueue(int v) {
    std::lock_guard<std::mutex> lg(m_);
    q_.push(v);
  }
  bool dequeue(int* v) {
    std::lock_guard<std::mutex> lg(m_);
    if (q_.empty()) return false;
    *v = q_.front();
    q_.pop();
    return true;
  }
  static const char* name() { return "std::mutex+queue"; }
};

#elif defined(USE_TWO_LOCK_QUEUE)

#include "concurrent_queue/two_lock_queue.h"
struct BenchQueue {
  concurrent_queue::TwoLockQueue q_;
  void init() {}
  void enqueue(int v) { q_.Enqueue(v); }
  bool dequeue(int* v) { return q_.Dequeue(v); }
  static const char* name() { return "TwoLockQueue"; }
};

#elif defined(USE_LOCK_FREE_QUEUE)

#include "concurrent_queue/lock_free_queue.h"
struct BenchQueue {
  concurrent_queue::LockFreeQueue q_;
  void init() {}
  void enqueue(int v) { q_.Enqueue(v); }
  bool dequeue(int* v) { return q_.Dequeue(v); }
  static const char* name() { return "LockFreeQueue"; }
};

#elif defined(USE_VYUKOV_BOUNDED_QUEUE)

#include "concurrent_queue/vyukov_bounded_queue.h"
struct BenchQueue {
  // Large bounded capacity to reduce producer backpressure during benchmarks.
  dvyukov::mpmc_bounded_queue<int> q_{1U << 22U};
  void init() {}
  void enqueue(int v) {
    unsigned int spins = 0;
    while (!q_.enqueue(v)) {
      if ((++spins & 63U) == 0U) std::this_thread::yield();
    }
  }
  bool dequeue(int* v) { return q_.dequeue(*v); }
  static const char* name() { return "Dvyukov MPMC"; }
};

#elif defined(USE_SHARDED_VYUKOV_QUEUE)

#include "concurrent_queue/sharded_vyukov_queue.h"
#if defined(DVYUKOV_SHARD_COUNT) && !defined(VYUKOV_SHARD_COUNT)
#define VYUKOV_SHARD_COUNT DVYUKOV_SHARD_COUNT
#endif
#ifndef VYUKOV_SHARD_COUNT
#define VYUKOV_SHARD_COUNT 16
#endif
#define VYUKOV_STR_IMPL(x) #x
#define VYUKOV_STR(x) VYUKOV_STR_IMPL(x)
struct BenchQueue {
  concurrent_queue::ShardedVyukovQueue<int, VYUKOV_SHARD_COUNT> q_{1U << 22U};
  void init() {}
  void enqueue(int v) {
    unsigned int spins = 0;
    while (!q_.Enqueue(v)) {
      if ((++spins & 63U) == 0U) {
        std::this_thread::yield();
      }
    }
  }
  bool dequeue(int* v) { return q_.Dequeue(*v); }
  static const char* name() {
    if constexpr (VYUKOV_SHARD_COUNT == 16) {
      return "ShardedVyukovQueue";
    }
    return "ShardedVyukovQueue(" VYUKOV_STR(VYUKOV_SHARD_COUNT) ")";
  }
};
#undef VYUKOV_STR
#undef VYUKOV_STR_IMPL

#elif defined(USE_MOODYCAMEL)

#include "concurrent_queue/moodycamel.h"
struct BenchQueue {
  moodycamel::ConcurrentQueue<int> q_;
  void init() {}
  void enqueue(int v) { q_.enqueue(v); }
  bool dequeue(int* v) { return q_.try_dequeue(*v); }
  static const char* name() { return "Moodycamel"; }
};

#elif defined(USE_TBB)

#include <tbb/concurrent_queue.h>
struct BenchQueue {
  tbb::concurrent_queue<int> q_;
  void init() {}
  void enqueue(int v) { q_.push(v); }
  bool dequeue(int* v) { return q_.try_pop(*v); }
  static const char* name() { return "TBB"; }
};

#elif defined(USE_SIMPLE_CONCURRENT_QUEUE)

#include "concurrent_queue/simple_concurrent_queue.h"
struct BenchQueue {
  concurrent_queue::SimpleConcurrentQueue<int> q_;
  void init() {}
  void enqueue(int v) { q_.Enqueue(v); }
  bool dequeue(int* v) { return q_.Dequeue(v); }
  static const char* name() { return "SimpleConcurrentQueue"; }
};

#else
#error \
    "Define one of: USE_MUTEX_QUEUE, USE_TWO_LOCK_QUEUE, USE_LOCK_FREE_QUEUE, USE_VYUKOV_BOUNDED_QUEUE, USE_SHARDED_VYUKOV_QUEUE, USE_MOODYCAMEL, USE_SIMPLE_CONCURRENT_QUEUE, USE_TBB"
#endif

// ============================================================
// Metrics collection
// ============================================================
struct Metrics {
  double wall_ms;
  double user_ms;
  double sys_ms;
  long peak_rss_kb;
  int consumed;
  int expected;
};

static double tv_to_ms(struct timeval& tv) { return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0; }

Metrics run_once(int np, int nc, int items_per_p) {
  BenchQueue q;
  q.init();
  const int total = np * items_per_p;
  std::atomic<int> consumed{0};
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  threads.reserve(static_cast<std::size_t>(np) + static_cast<std::size_t>(nc));

  struct rusage ru_start, ru_end;
  getrusage(RUSAGE_SELF, &ru_start);
  auto t0 = std::chrono::high_resolution_clock::now();

  for (int t = 0; t < np; t++)
    threads.emplace_back([&q, items_per_p]() {
      for (int i = 0; i < items_per_p; i++) q.enqueue(i);
    });

  for (int t = 0; t < nc; t++)
    threads.emplace_back([&q, &consumed, &done]() {
      int v;
      while (true) {
        if (q.dequeue(&v)) {
          consumed.fetch_add(1, std::memory_order_relaxed);
        } else if (done.load(std::memory_order_acquire)) {
          while (q.dequeue(&v)) consumed.fetch_add(1, std::memory_order_relaxed);
          break;
        }
      }
    });

  for (int i = 0; i < np; i++) threads[i].join();
  done.store(true, std::memory_order_release);
  for (int i = np; i < (int)threads.size(); i++) threads[i].join();

  auto t1 = std::chrono::high_resolution_clock::now();
  getrusage(RUSAGE_SELF, &ru_end);

  Metrics m;
  m.wall_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  m.user_ms = tv_to_ms(ru_end.ru_utime) - tv_to_ms(ru_start.ru_utime);
  m.sys_ms = tv_to_ms(ru_end.ru_stime) - tv_to_ms(ru_start.ru_stime);
  m.peak_rss_kb = ru_end.ru_maxrss;
  m.consumed = consumed.load();
  m.expected = total;
  return m;
}

static bool parse_positive_int(const char* text, int* out) {
  if (!text || text[0] == '\0') return false;
  char* end = nullptr;
  const long value = std::strtol(text, &end, 10);
  if (end == text || *end != '\0' || value <= 0 || value > INT_MAX) {
    return false;
  }
  *out = static_cast<int>(value);
  return true;
}

int main(int argc, char* argv[]) {
  int np = 4, nc = 4, items = 200000, rounds = 5;

  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-p") && i + 1 < argc) {
      if (!parse_positive_int(argv[++i], &np)) return 2;
    } else if (!strcmp(argv[i], "-c") && i + 1 < argc) {
      if (!parse_positive_int(argv[++i], &nc)) return 2;
    } else if (!strcmp(argv[i], "-n") && i + 1 < argc) {
      if (!parse_positive_int(argv[++i], &items)) return 2;
    } else if (!strcmp(argv[i], "-r") && i + 1 < argc) {
      if (!parse_positive_int(argv[++i], &rounds)) return 2;
    }
  }
  if (rounds <= 0) return 2;

  double total_wall = 0, total_user = 0, total_sys = 0;
  long peak_rss = 0;
  bool ok = true;

  for (int r = 0; r < rounds; r++) {
    Metrics m = run_once(np, nc, items);
    total_wall += m.wall_ms;
    total_user += m.user_ms;
    total_sys += m.sys_ms;
    if (m.peak_rss_kb > peak_rss) peak_rss = m.peak_rss_kb;
    if (m.consumed != m.expected) ok = false;
  }

  double avg_wall = total_wall / rounds;
  double avg_user = total_user / rounds;
  double avg_sys = total_sys / rounds;
  int total_ops = np * items;
  double ops_sec = total_ops / (avg_wall / 1000.0);

  // Output: tab-separated for easy parsing by the script
  // name \t wall_ms \t user_ms \t sys_ms \t peak_rss_kb \t ops/sec \t ok
  printf("%s\t%.2f\t%.2f\t%.2f\t%ld\t%.0f\t%s\n", BenchQueue::name(), avg_wall, avg_user, avg_sys,
         peak_rss, ops_sec, ok ? "OK" : "FAIL");

  return ok ? 0 : 1;
}
