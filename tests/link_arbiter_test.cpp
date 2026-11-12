// Standalone unit test for LinkArbiter/LinkPort (src/link_arbiter.h),
// driven against a hand-rolled fake backend like line_timing_model_test.cpp.
// Covers: request and response latency, the per-port rate, the queue limit
// as backpressure, posted writes, round-robin fairness when the backend
// takes one request per cycle, head-of-line blocking confined to one port,
// commit-order independence, and a port unregistering when destroyed.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <set>
#include <vector>

#include "../src/link_arbiter.h"

namespace {
int checks = 0;
void check(bool cond, const char* msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg);
    std::abort();
  }
}

// Completes each read `latency` cycles after issue; accepts at most
// `per_cycle` requests per cycle (0 = any) and never an address in
// `refuse`. Records (cycle, addr) of everything accepted.
struct FakeBackend : IMemoryTimingModel {
  uint64_t latency = 3, now = 0;
  uint32_t per_cycle = 0, taken = 0;
  std::set<uint32_t> refuse;
  std::vector<std::pair<uint64_t, uint32_t>> reads, writes;
  std::deque<std::pair<uint64_t, std::function<void()>>> pending;
  void tick(uint64_t cycle) override {
    now = cycle;
    taken = 0;
    while (!pending.empty() && pending.front().first <= now) {
      auto callback = std::move(pending.front().second);
      pending.pop_front();
      callback();
    }
  }
  bool full(uint32_t addr) const { return (per_cycle && taken >= per_cycle) || refuse.count(addr); }
  bool try_issue_read(uint32_t addr, std::function<void()> on_complete) override {
    if (full(addr)) return false;
    taken++;
    reads.emplace_back(now, addr);
    pending.emplace_back(now + latency, std::move(on_complete));
    return true;
  }
  bool try_issue_write(uint32_t addr) override {
    if (full(addr)) return false;
    taken++;
    writes.emplace_back(now, addr);
    return true;
  }
};

struct Rig {
  FakeBackend* backend = new FakeBackend;
  std::shared_ptr<LinkArbiter> arbiter{std::make_shared<LinkArbiter>(std::unique_ptr<IMemoryTimingModel>(backend))};
  uint64_t cycle = 0;
  void step(LinkPort& p) { p.tick(++cycle); }
};

void test_latency() {
  Rig rig;
  LinkPort port(rig.arbiter, LinkConfig{4, 1, 16});
  rig.step(port);  // cycle 1
  uint64_t done_at = 0;
  check(port.try_issue_read(0x40, [&] { done_at = rig.cycle; }), "read accepted");
  check(rig.backend->reads.empty(), "never forwarded in the issuing cycle");
  for (int i = 0; i < 20 && !done_at; ++i) rig.step(port);
  check(rig.backend->reads.size() == 1 && rig.backend->reads[0].first == 5, "forwarded at issue + latency (1 + 4)");
  // backend completes at 5 + 3 = 8; the response takes another 4 cycles
  check(done_at == 12, "completion delivered latency cycles after the backend completes");
}

void test_rate_and_queue() {
  Rig rig;
  LinkPort port(rig.arbiter, LinkConfig{1, 1, 3});
  rig.step(port);
  check(port.try_issue_read(0x00, [] {}), "1st accepted");
  check(port.try_issue_write(0x40), "2nd accepted");
  check(port.try_issue_read(0x80, [] {}), "3rd accepted");
  check(!port.try_issue_read(0xC0, [] {}), "4th refused: queue holds 3 unforwarded requests");
  check(port.counters().refused == 1, "refusal counted");
  rig.step(port);  // cycle 2: one forwarded
  check(rig.backend->reads.size() == 1 && rig.backend->writes.empty(), "rate 1: one request per cycle");
  check(port.try_issue_read(0xC0, [] {}), "space again after a forward");
  rig.step(port);
  rig.step(port);
  check(rig.backend->writes.size() == 1 && rig.backend->writes[0].first == 3, "write forwarded in order");
  check(rig.backend->reads.size() == 2 && rig.backend->reads[1].first == 4, "third request a cycle later");

  Rig wide;
  LinkPort unlimited(wide.arbiter, LinkConfig{1, 0, 16});
  wide.step(unlimited);
  for (uint32_t a = 0; a < 5; ++a) unlimited.try_issue_read(a * 64, [] {});
  wide.step(unlimited);
  check(wide.backend->reads.size() == 5, "rate 0: everything ready is forwarded at once");
}

void test_round_robin() {
  Rig rig;
  rig.backend->per_cycle = 1;
  LinkPort a(rig.arbiter, LinkConfig{1, 0, 16}), b(rig.arbiter, LinkConfig{1, 0, 16});
  a.tick(++rig.cycle);
  for (uint32_t i = 0; i < 4; ++i) {
    a.try_issue_read(0x1000 + i * 64, [] {});
    b.try_issue_read(0x2000 + i * 64, [] {});
  }
  for (int i = 0; i < 8; ++i) a.tick(++rig.cycle);
  int from_a = 0, alternations = 0;
  for (size_t i = 0; i < rig.backend->reads.size(); ++i) {
    from_a += rig.backend->reads[i].second < 0x2000;
    if (i && (rig.backend->reads[i].second < 0x2000) != (rig.backend->reads[i - 1].second < 0x2000)) alternations++;
  }
  check(rig.backend->reads.size() == 8 && from_a == 4, "both ports served equally");
  check(alternations == 7, "ports alternate when the backend takes one request per cycle");
}

void test_head_of_line_per_port() {
  Rig rig;
  rig.backend->refuse = {0x1000};
  LinkPort a(rig.arbiter, LinkConfig{1, 0, 16}), b(rig.arbiter, LinkConfig{1, 0, 16});
  a.tick(++rig.cycle);
  a.try_issue_read(0x1000, [] {});
  a.try_issue_read(0x1040, [] {});
  b.try_issue_read(0x2000, [] {});
  for (int i = 0; i < 3; ++i) a.tick(++rig.cycle);
  check(rig.backend->reads.size() == 1 && rig.backend->reads[0].second == 0x2000,
        "a refused head blocks its own port only");
  rig.backend->refuse.clear();
  a.tick(++rig.cycle);
  check(rig.backend->reads.size() == 3, "blocked port drains once the backend accepts");
}

void test_commit_order_independent() {
  // Every owner ticks its port before issuing (the IMemoryTimingModel
  // contract); whichever port's owner commits first in a cycle, a request
  // issued in that cycle reaches the backend in the same later cycle.
  for (int order = 0; order < 2; ++order) {
    Rig rig;
    LinkPort a(rig.arbiter, LinkConfig{2, 0, 16}), b(rig.arbiter, LinkConfig{2, 0, 16});
    a.tick(++rig.cycle);
    ++rig.cycle;  // cycle 2
    if (order == 0) {
      a.tick(rig.cycle);
      b.tick(rig.cycle);
      b.try_issue_read(0x80, [] {});
    } else {
      b.tick(rig.cycle);
      b.try_issue_read(0x80, [] {});
      a.tick(rig.cycle);
    }
    while (rig.backend->reads.empty() && rig.cycle < 20) a.tick(++rig.cycle);
    check(rig.backend->reads[0].first == 4, "forward cycle does not depend on commit order");
  }
}

void test_port_unregisters() {
  Rig rig;
  LinkPort keep(rig.arbiter, LinkConfig{1, 0, 16});
  {
    LinkPort gone(rig.arbiter, LinkConfig{1, 0, 16});
    keep.tick(++rig.cycle);
  }
  keep.tick(++rig.cycle);
  keep.try_issue_write(0x40);
  keep.tick(++rig.cycle);
  check(rig.backend->writes.size() == 1, "arbiter keeps working after a port is destroyed");
}

}  // namespace

int main() {
  test_latency();
  test_rate_and_queue();
  test_round_robin();
  test_head_of_line_per_port();
  test_commit_order_independent();
  test_port_unregisters();
  std::printf("link_arbiter_test: %d checks passed\n", checks);
  return 0;
}
