// Standalone unit test for the ElasticFifo primitive (§9, closing
// paragraph): "Unit-test the ElasticFifo primitive in complete isolation
// first ... before wiring it into any node." Drives valid_in/ready_out
// directly across many cycles and asserts occupied/count/ready_in/valid_out
// at each step. Not built by the main Makefile target; compile directly:
//   g++ -std=c++17 -I../src -o elastic_fifo_test elastic_fifo_test.cpp && ./elastic_fifo_test
#include <cassert>
#include <cstdio>
#include <cstdlib>

#include "../src/elastic_fifo.h"

namespace {
int checks = 0;
void check(bool cond, const char* msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg);
    std::abort();
  }
}
}  // namespace

// depth=1 IS an Elastic Register: verify the exact §2.2 formulas.
void test_er_basic() {
  ElasticFifo er(1);
  check(!er.valid_out(), "empty ER: valid_out == false");
  check(er.ready_in(false), "empty ER: ready_in == true regardless of ready_out");
  check(er.ready_in(true), "empty ER: ready_in == true regardless of ready_out");

  // fired_in only (no downstream ready): occupied becomes true.
  er.commit(/*fired_in=*/true, /*fired_out=*/false, 0xAAAAAAAA);
  check(er.valid_out(), "after fired_in: valid_out == true");
  check(er.front() == 0xAAAAAAAAu, "after fired_in: data == injected value");

  // Occupied, downstream not ready: ready_in must be false (no bypass).
  check(!er.ready_in(false), "occupied ER, ready_out=0: ready_in == false");
  // Occupied, downstream ready: ready_in true (would drain this cycle).
  check(er.ready_in(true), "occupied ER, ready_out=1: ready_in == true (fired_out)");

  // Drain only.
  er.commit(/*fired_in=*/false, /*fired_out=*/true, 0);
  check(!er.valid_out(), "after fired_out only: valid_out == false");
}

// fired_in && fired_out same cycle: full throughput, new data replaces old.
void test_er_same_cycle_throughput() {
  ElasticFifo er(1);
  er.commit(true, false, 1);
  check(er.front() == 1u, "seed value 1");
  for (uint32_t v = 2; v <= 100; ++v) {
    check(er.valid_out(), "chain: stays occupied while streaming");
    check(er.ready_in(true), "chain: ready_in true when downstream ready (same-cycle drain+refill)");
    er.commit(/*fired_in=*/true, /*fired_out=*/true, v);
    check(er.front() == v, "chain: front reflects newly injected value immediately");
  }
}

// N-deep FIFO: capacity, ordering, and the ready_in formula at exactly-full.
void test_fifo_depth_n() {
  const int N = 3;
  ElasticFifo f(N);
  check(f.count() == 0 && !f.valid_out(), "empty N-FIFO");
  for (int i = 0; i < N; ++i) {
    check(f.ready_in(false), "N-FIFO: ready while count < depth, regardless of ready_out");
    f.commit(true, false, static_cast<uint32_t>(100 + i));
    check(f.count() == i + 1, "N-FIFO: count increments on fired_in");
  }
  check(f.count() == N, "N-FIFO: now full");
  // Full, downstream not ready: must NOT accept (no silent overflow).
  check(!f.ready_in(false), "full N-FIFO, ready_out=0: ready_in == false");
  // Full, downstream ready: ready_in true (drains this cycle, room for one more).
  check(f.ready_in(true), "full N-FIFO, ready_out=1: ready_in == true");
  check(f.front() == 100u, "N-FIFO preserves FIFO order (oldest first)");

  // Drain one, inject one, same cycle: order must still hold (pop-then-push).
  f.commit(/*fired_in=*/true, /*fired_out=*/true, 999);
  check(f.count() == N, "N-FIFO: count unchanged on simultaneous fired_in+fired_out at full");
  check(f.front() == 101u, "N-FIFO: after pop+push, front is now the next-oldest value");
}

// Never-connected-downstream case: an empty FIFO is always ready to accept,
// independent of ready_out (matches the ER formula, no special-casing).
void test_empty_always_ready_regardless_of_downstream() {
  ElasticFifo f(4);
  check(f.ready_in(false), "empty FIFO: ready_in true even if ready_out is permanently false");
}

int main() {
  test_er_basic();
  test_er_same_cycle_throughput();
  test_fifo_depth_n();
  test_empty_always_ready_regardless_of_downstream();
  std::printf("ElasticFifo unit test: %d checks passed\n", checks);
  return 0;
}
