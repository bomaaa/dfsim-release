// Standalone unit test for the AddressGenerator primitive (memory-mapped
// IO plan: see addr_gen.h's header comment for why its carry/completion
// semantics deliberately differ from the literal RTL FSM). Hand-verifies
// the exact iteration/wrap/carry sequence and done() boundary against
// hand-computed tables, including non-unit inc/start values, before
// anything else (MemLoadNode/MemStoreNode) depends on it.
//   g++ -std=c++17 -I../src -o addr_gen_test addr_gen_test.cpp && ./addr_gen_test
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../src/addr_gen.h"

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

// Single axis, DimX=5, everything else default (one no-op pass): must
// visit exactly 5 addresses, 0,4,8,12,16 (word_bytes=4, ld=1), then done.
void test_1d_basic() {
  AddressGenerator ag(/*x=*/{5, 1, 1, 0}, /*y=*/{}, /*z=*/{}, /*base=*/0, /*word_bytes=*/4);
  std::vector<uint32_t> seen;
  for (int i = 0; i < 5; ++i) {
    check(!ag.done(), "1D: not done before the 5th access");
    seen.push_back(ag.current_addr());
    ag.advance();
  }
  check(ag.done(), "1D: done after exactly 5 accesses");
  check(ag.total_accesses_issued() == 5, "1D: total_accesses_issued == 5");
  std::vector<uint32_t> expect = {0, 4, 8, 12, 16};
  check(seen == expect, "1D: address sequence matches 0,4,8,12,16");
}

// 2D, X innermost (DimX=3) nested in Y (DimY=2), LdX=1 LdY=10, base=0x1000.
// Must visit exactly 3*2=6 addresses in row-major (X-fastest) order.
void test_2d_nested_order_and_base() {
  AddressGenerator ag(/*x=*/{3, 1, 1, 0}, /*y=*/{2, 1, 10, 0}, /*z=*/{}, /*base=*/0x1000,
                       /*word_bytes=*/4);
  std::vector<uint32_t> seen;
  for (int i = 0; i < 6; ++i) {
    check(!ag.done(), "2D: not done before the 6th access");
    seen.push_back(ag.current_addr());
    ag.advance();
  }
  check(ag.done(), "2D: done after exactly 6 accesses");
  // (x,y): (0,0)(1,0)(2,0)(0,1)(1,1)(2,1) -> addr = (x*1+y*10)*4 + 0x1000
  std::vector<uint32_t> expect = {
      0x1000 + 0 * 4,  0x1000 + 1 * 4,  0x1000 + 2 * 4,
      0x1000 + 10 * 4, 0x1000 + 11 * 4, 0x1000 + 12 * 4,
  };
  check(seen == expect, "2D: address sequence matches hand-computed row-major table");
}

// Non-unit inc/start: DimX=10, IncX=3, StartX=1 -> visits 1,4,7,10(wrap).
// Index 10 is NOT < DimX=10, so the axis wraps after 3 steps (1,4,7), not
// after reaching exactly DimX -- confirms done() generalizes correctly to
// inc != 1 (a precomputed dim/inc-style total would need this exact
// per-axis simulation to get right, which is why done() is a latched flag
// instead -- see addr_gen.h's header comment).
void test_nonunit_inc_and_start() {
  AddressGenerator ag(/*x=*/{10, 3, 1, 1}, /*y=*/{}, /*z=*/{}, /*base=*/0, /*word_bytes=*/4);
  std::vector<uint32_t> seen_idx;  // reconstruct index from addr (ld=1,word_bytes=4,base=0)
  int count = 0;
  while (!ag.done()) {
    seen_idx.push_back(ag.current_addr() / 4);
    ag.advance();
    count++;
    check(count <= 10, "non-unit inc: terminates within a sane bound (no infinite loop)");
  }
  std::vector<uint32_t> expect = {1, 4, 7};
  check(seen_idx == expect, "non-unit inc/start: visits exactly 1,4,7 then wraps");
  check(ag.total_accesses_issued() == 3, "non-unit inc/start: exactly 3 accesses issued");
}

// 3D sweep, Z outermost: confirm total = DimX*DimY*DimZ and strict
// X-fastest/Z-slowest ordering across a full cube.
void test_3d_full_sweep_count_and_order() {
  AddressGenerator ag(/*x=*/{2, 1, 1, 0}, /*y=*/{2, 1, 2, 0}, /*z=*/{2, 1, 4, 0}, /*base=*/0,
                       /*word_bytes=*/4);
  std::vector<uint32_t> seen;
  while (!ag.done()) {
    seen.push_back(ag.current_addr() / 4);
    ag.advance();
  }
  check(seen.size() == 8, "3D: exactly 2*2*2=8 accesses");
  // x + y*2 + z*4, x fastest: 0,1,2,3,4,5,6,7 in order.
  std::vector<uint32_t> expect = {0, 1, 2, 3, 4, 5, 6, 7};
  check(seen == expect, "3D: X-fastest/Z-slowest ordering matches 0..7");
}

int main() {
  test_1d_basic();
  test_2d_nested_order_and_base();
  test_nonunit_inc_and_start();
  test_3d_full_sweep_count_and_order();
  std::printf("AddressGenerator unit test: %d checks passed\n", checks);
  return 0;
}
