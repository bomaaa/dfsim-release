// Standalone unit test for LineTimingModel (src/line_timing_model.h),
// driven against a hand-rolled fake backend, same pattern as
// mem_node_test.cpp. Covers: one backend read per line with every waiting
// read completing exactly once and never synchronously, line-buffer hits,
// the in-flight line limit as backpressure, sequential prefetch, write
// combining (full line, idle flush, eviction), and write backpressure when
// the backend refuses.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>

#include "../src/line_timing_model.h"

namespace {
int checks = 0;
void check(bool cond, const char* msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg);
    std::abort();
  }
}

// Completes each read `latency` cycles after issue; accepts writes only
// while `accept_writes` is set. Records every request it accepted.
struct FakeBackend : IMemoryTimingModel {
  uint64_t latency = 3, now = 0;
  bool accept_writes = true;
  std::vector<uint32_t> reads, writes;
  std::deque<std::pair<uint64_t, std::function<void()>>> pending;
  void tick(uint64_t cycle) override {
    now = cycle;
    while (!pending.empty() && pending.front().first <= now) {
      auto callback = std::move(pending.front().second);
      pending.pop_front();
      callback();
    }
  }
  bool try_issue_read(uint32_t addr, std::function<void()> on_complete) override {
    reads.push_back(addr);
    pending.emplace_back(now + latency, std::move(on_complete));
    return true;
  }
  bool try_issue_write(uint32_t addr) override {
    if (!accept_writes) return false;
    writes.push_back(addr);
    return true;
  }
};

struct Rig {
  FakeBackend* backend;
  LineTimingModel model;
  uint64_t cycle = 0;
  explicit Rig(LineTimingConfig cfg) : backend(new FakeBackend), model(std::unique_ptr<IMemoryTimingModel>(backend), cfg) {}
  void run(int cycles) {
    for (int i = 0; i < cycles; ++i) model.tick(++cycle);
  }
};

void test_one_read_per_line() {
  Rig rig({});
  rig.run(1);
  int done = 0;
  for (uint32_t w = 0; w < 16; ++w) check(rig.model.try_issue_read(0x1000 + 4 * w, [&] { done++; }), "read accepted");
  check(done == 0, "no read completes synchronously");
  check(rig.backend->reads.size() == 1 && rig.backend->reads[0] == 0x1000, "one backend read for the whole line");
  rig.run(5);
  check(done == 16, "every merged read completes exactly once");
  bool hit = false;
  check(rig.model.try_issue_read(0x1008, [&] { hit = true; }), "buffered read accepted");
  check(!hit, "a buffer hit does not complete synchronously");
  rig.run(1);
  check(hit && rig.backend->reads.size() == 1, "a buffer hit completes next cycle without a backend read");
}

void test_miss_limit_and_prefetch() {
  LineTimingConfig cfg;
  cfg.miss_lines = 2;
  Rig limited(cfg);
  limited.run(1);
  check(limited.model.try_issue_read(0x0, [] {}) && limited.model.try_issue_read(0x40, [] {}), "two lines in flight");
  check(!limited.model.try_issue_read(0x80, [] {}), "a third line is refused at the in-flight limit");
  limited.run(5);
  check(limited.model.try_issue_read(0x80, [] {}), "accepted once a line completes");

  cfg = {};
  cfg.prefetch = 2;
  Rig prefetching(cfg);
  prefetching.run(1);
  prefetching.model.try_issue_read(0x100, [] {});
  prefetching.run(1);
  const auto& reads = prefetching.backend->reads;
  check(reads.size() == 3 && reads[1] == 0x140 && reads[2] == 0x180, "the next two lines are prefetched");
}

void test_write_combining() {
  LineTimingConfig cfg;
  cfg.write_lines = 1;
  cfg.write_idle = 10;
  Rig rig(cfg);
  rig.run(1);
  for (uint32_t w = 0; w < 16; ++w) check(rig.model.try_issue_write(0x2000 + 4 * w), "write accepted");
  rig.run(1);
  check(rig.backend->writes.size() == 1 && rig.backend->writes[0] == 0x2000, "a full line is one backend write");
  rig.model.try_issue_write(0x3000);
  rig.model.try_issue_write(0x4000);  // evicts the 0x3000 entry, the only one
  rig.run(1);
  check(rig.backend->writes.size() == 2 && rig.backend->writes[1] == 0x3000, "eviction writes the oldest line");
  rig.run(12);
  check(rig.backend->writes.size() == 3 && rig.backend->writes[2] == 0x4000, "an idle partial line is flushed");

  Rig refused(cfg);
  refused.backend->accept_writes = false;
  refused.run(1);
  refused.model.try_issue_write(0x0);
  refused.model.try_issue_write(0x40);  // queues 0x0 behind a refusing backend
  check(!refused.model.try_issue_write(0x80), "writes are refused once the queue is full");
  refused.backend->accept_writes = true;
  refused.run(1);
  check(refused.model.try_issue_write(0x80), "writes resume once the backend drains the queue");
}
}  // namespace

int main() {
  test_one_read_per_line();
  test_miss_limit_and_prefetch();
  test_write_combining();
  std::printf("line_timing_model_test: %d checks passed\n", checks);
  return 0;
}
