// Standalone unit test for SpmTimingModel (src/spm_timing_model.h) and the
// read-modify-write cost of an accumulating store through LineTimingModel:
// one access per bank per cycle, read latency, posted writes, completions
// never synchronous; a line of accumulates costs one line read and one
// line write.
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>

#include "../src/line_timing_model.h"
#include "../src/spm_timing_model.h"

namespace {
int checks = 0;
void check(bool cond, const char* msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg);
    std::abort();
  }
}

void test_banks() {
  SpmTimingModel spm(SpmConfig{4, 2});
  spm.tick(1);
  int done = 0;
  check(spm.try_issue_read(0x0, [&] { done++; }), "bank 0 free");
  check(!spm.try_issue_read(0x10, [&] { done++; }), "0x10 is bank 0 again: refused this cycle");
  check(spm.try_issue_write(0x4), "bank 1 free");
  check(spm.try_issue_accumulate(0x8), "an accumulate is one access (bank 2)");
  check(!spm.try_issue_write(0x18), "bank 2 taken by the accumulate");
  check(done == 0, "never completes synchronously");
  spm.tick(2);
  check(spm.try_issue_read(0x10, [&] { done++; }), "bank 0 free again next cycle");
  check(done == 0, "latency 2: not yet");
  spm.tick(3);
  check(done == 1, "first read completes at issue + 2");
  spm.tick(4);
  check(done == 2, "second read completes a cycle later");
  check(spm.counters().conflicts == 2 && spm.counters().writes == 2, "conflicts and writes counted");
}

struct FakeBackend : IMemoryTimingModel {
  uint64_t now = 0;
  std::vector<uint32_t> reads, writes;
  std::deque<std::pair<uint64_t, std::function<void()>>> pending;
  void tick(uint64_t cycle) override {
    now = cycle;
    while (!pending.empty() && pending.front().first <= now) {
      auto cb = std::move(pending.front().second);
      pending.pop_front();
      cb();
    }
  }
  bool try_issue_read(uint32_t addr, std::function<void()> cb) override {
    reads.push_back(addr);
    pending.emplace_back(now + 3, std::move(cb));
    return true;
  }
  bool try_issue_write(uint32_t addr) override {
    writes.push_back(addr);
    return true;
  }
};

void test_line_accumulate() {
  auto* backend = new FakeBackend;
  LineTimingConfig cfg;
  cfg.line_bytes = 64;
  LineTimingModel lines(std::unique_ptr<IMemoryTimingModel>(backend), cfg);
  uint64_t cycle = 0;
  lines.tick(++cycle);
  for (uint32_t w = 0; w < 16; ++w) check(lines.try_issue_accumulate(0x400 + 4 * w), "accumulate accepted");
  for (int i = 0; i < 10; ++i) lines.tick(++cycle);
  check(backend->reads.size() == 1 && backend->reads[0] == 0x400, "one line read for 16 accumulates");
  check(backend->writes.size() == 1 && backend->writes[0] == 0x400, "one line write for 16 accumulates");
}

}  // namespace

int main() {
  test_banks();
  test_line_accumulate();
  std::printf("spm_timing_model_test: %d checks passed\n", checks);
  return 0;
}
