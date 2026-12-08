// aleks2 (720p60 step 15): Aurora's render worker queue (extern/aurora/lib/gfx/render_worker.cpp, BoundedQueue) with
// its consumer sleeping on its own mutex. Built and run by test-render-worker-queue.sh, under ThreadSanitizer when the
// compiler has it.
//
// Checks: every item pushed by several producers is popped exactly once and in order per producer; a full queue
// blocks its producers until the consumer pops; pop_for times out on an empty queue and returns as soon as an item
// arrives; close wakes a sleeping consumer and refuses later pushes; no wake-up is lost when pushes race the consumer
// going to sleep (many short bursts with pauses).
#include "gfx/render_worker.hpp"
#include "thread.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

// render_worker.cpp starts its thread through aurora::thread (lib/thread.cpp, which needs SDL); the queue does not.
namespace aurora::thread {
void set_current(const Options&) noexcept {}
} // namespace aurora::thread

using aurora::gfx::render_worker::BoundedQueue;
using aurora::gfx::render_worker::ItemType;
using aurora::gfx::render_worker::QueueItem;
using namespace std::chrono_literals;

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
}

QueueItem item(uint64_t producer, uint64_t n) {
  QueueItem it;
  it.type = ItemType::Sync;
  it.frameId = producer;
  it.passIndex = static_cast<uint32_t>(n);
  return it;
}

void test_many_producers() {
  constexpr int kProducers = 3;
  constexpr uint32_t kPerProducer = 20000;
  BoundedQueue q{16};  // small: producers hit the full queue often
  std::vector<std::thread> producers;
  for (int p = 0; p < kProducers; ++p) {
    producers.emplace_back([&q, p] {
      for (uint32_t n = 0; n < kPerProducer; ++n) {
        q.push(item(p, n));
        if ((n & 1023) == 0) {
          std::this_thread::sleep_for(200us);  // let the consumer fall asleep now and then
        }
      }
    });
  }
  std::vector<uint32_t> next(kProducers, 0);
  uint64_t got = 0;
  bool ordered = true;
  const auto start = std::chrono::steady_clock::now();
  while (got < uint64_t{kProducers} * kPerProducer) {
    bool closed = false;
    auto it = q.pop_for(5ms, closed);
    if (!it) {
      if (std::chrono::steady_clock::now() - start > 60s) {
        break;
      }
      continue;
    }
    ordered = ordered && it->passIndex == next[it->frameId];
    next[it->frameId] = it->passIndex + 1;
    ++got;
  }
  for (auto& t : producers) {
    t.join();
  }
  check(got == uint64_t{kProducers} * kPerProducer, "every pushed item popped");
  check(ordered, "items of one producer popped in push order");
  check(q.size() == 0, "queue empty at the end");
}

void test_timeout_and_prompt_wake() {
  BoundedQueue q{4};
  bool closed = false;
  auto t0 = std::chrono::steady_clock::now();
  auto none = q.pop_for(20ms, closed);
  auto waited = std::chrono::steady_clock::now() - t0;
  check(!none && !closed, "empty queue: pop_for times out, not closed");
  check(waited >= 19ms, "pop_for waits its timeout");

  // A consumer asleep with a long timeout returns soon after a push.
  std::atomic<bool> pushed{false};
  std::thread producer([&] {
    std::this_thread::sleep_for(30ms);
    q.push(item(0, 7));
    pushed = true;
  });
  t0 = std::chrono::steady_clock::now();
  auto it = q.pop_for(5000ms, closed);
  waited = std::chrono::steady_clock::now() - t0;
  producer.join();
  check(it.has_value() && it->passIndex == 7, "sleeping consumer gets the pushed item");
  check(waited < 1000ms, "sleeping consumer woken by the push, not by its timeout");
}

void test_close() {
  BoundedQueue q{4};
  std::thread closer([&] {
    std::this_thread::sleep_for(30ms);
    q.close();
  });
  bool closed = false;
  const auto t0 = std::chrono::steady_clock::now();
  auto it = q.pop_for(5000ms, closed);
  const auto waited = std::chrono::steady_clock::now() - t0;
  closer.join();
  check(!it && closed, "close wakes the consumer and reports closed");
  check(waited < 1000ms, "close wakes the consumer promptly");
  check(!q.push(item(0, 1)), "push after close is refused");

  // close also releases a producer blocked on a full queue
  BoundedQueue full{1};
  full.push(item(0, 0));
  std::atomic<int> result{-1};
  std::thread blocked([&] { result = full.push(item(0, 1)) ? 1 : 0; });
  std::this_thread::sleep_for(30ms);
  check(result.load() == -1, "producer blocks on a full queue");
  full.close();
  blocked.join();
  check(result.load() == 0, "close releases the blocked producer, whose push fails");

  q.reset();
  check(q.push(item(0, 2)), "push after reset is accepted");
  it = q.pop_for(10ms, closed);
  check(it.has_value() && !closed, "pop after reset");
}
} // namespace

int main() {
  test_timeout_and_prompt_wake();
  test_close();
  test_many_producers();
  if (g_failures != 0) {
    std::printf("render_worker_queue_test: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("render_worker_queue_test: all passed\n");
  return 0;
}
