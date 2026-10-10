// Standalone unit test for MemLoadNode/MemStoreNode, driven directly (no
// Graph/Simulator) by hand-ticking Phase A/B/C, same pattern as
// fork_chain_test.cpp. Covers: a basic load from a pre-seeded region, a
// basic store, two nodes sharing one MemoryRegion (cross-tile
// read-after-write), and the outstanding-request-counter boundary (never
// exceeds max_outstanding, and the full value set still arrives correctly
// once backpressure lifts).
//   g++ -std=c++17 -Wall -Wextra -O0 -g -o mem_node_test mem_node_test.cpp
//     ../build/mem_load_node.o ../build/mem_store_node.o ../build/mem_image.o
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "../src/mem_load_node.h"
#include "../src/mem_store_node.h"
#include "../src/memory_region.h"
#include "../src/stats.h"
#include "../src/timing_model.h"

namespace {
int checks = 0;
void check(bool cond, const char* msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg);
    std::abort();
  }
}

// Captures the last-sampled "outstanding_occupancy" gauge via the real
// public StatsRecorder interface -- not a test-only backdoor.
struct CaptureRecorder : StatsRecorder {
  double last_outstanding = -1;
  void tally(const char*) override {}
  void sample(const char* name, double v) override {
    if (std::string(name) == "outstanding_occupancy") last_outstanding = v;
  }
};

// A deliberately out-of-order backend: completions are queued up and
// fired on demand in whatever order the test asks for, independent of
// issue order. Used to verify the GENERAL property that MemLoadNode
// always re-sequences delivery back into strict issue order (see
// mem_load_node.h's PendingRead/std::list design) -- a property that
// must hold against ANY backend, not just Ramulator2, which is exactly
// why this test uses a tiny hand-rolled fake rather than the real thing.
struct OutOfOrderTimingModel : IMemoryTimingModel {
  void tick(uint64_t) override {}
  bool try_issue_read(uint32_t addr, std::function<void()> on_complete) override {
    pending.push_back({addr, std::move(on_complete)});
    return true;
  }
  bool try_issue_write(uint32_t) override { return true; }
  // Fires every currently-pending completion in REVERSE of issue order,
  // synchronously, right now.
  void complete_all_reverse() {
    for (auto it = pending.rbegin(); it != pending.rend(); ++it) it->second();
    pending.clear();
  }
  std::vector<std::pair<uint32_t, std::function<void()>>> pending;
};
}  // namespace

void test_basic_load() {
  MemoryRegion region("R");
  for (int i = 0; i < 8; i++) region.write32(0x1000 + i * 4, 100 + i);

  AddressGenerator ag(/*x=*/{8, 1, 1, 0}, {}, {}, /*base=*/0x1000, 4);
  FixedLatencyTimingModel timing(/*latency=*/2);
  MemLoadNode node("ld0", ag, &region, /*max_outstanding=*/8, &timing);

  std::vector<uint32_t> received;
  for (int cyc = 0; cyc < 20 && received.size() < 8; cyc++) {
    node.begin_cycle(cyc);
    node.propagate_valid();
    Channel& out = node.outputs_mut()[0];
    out.ready = true;  // consumer always ready
    if (out.valid && out.ready) received.push_back(out.data);
    node.commit(cyc);
  }
  check(received.size() == 8, "basic load: received all 8 values");
  for (int i = 0; i < 8; i++) {
    check(received[i] == static_cast<uint32_t>(100 + i),
          "basic load: value order matches memory contents");
  }
  check(node.exhausted(), "basic load: node reports exhausted after draining");
  check(!node.has_token(), "basic load: no token left once drained");
}

void test_outstanding_counter_boundary() {
  MemoryRegion region("R");
  for (int i = 0; i < 10; i++) region.write32(i * 4, 1000 + i);

  AddressGenerator ag(/*x=*/{10, 1, 1, 0}, {}, {}, /*base=*/0, 4);
  FixedLatencyTimingModel timing(/*latency=*/5);
  MemLoadNode node("ld1", ag, &region, /*max_outstanding=*/2, &timing);

  CaptureRecorder rec;
  double max_seen = 0;
  // Consumer never accepts for 30 cycles -- outstanding must plateau at
  // exactly max_outstanding=2 and never exceed it.
  for (int cyc = 0; cyc < 30; cyc++) {
    node.begin_cycle(cyc);
    node.propagate_valid();
    Channel& out = node.outputs_mut()[0];
    out.ready = false;
    node.collect_stats(rec);  // sampled pre-commit, matches StatsCollector's real timing
    if (rec.last_outstanding > max_seen) max_seen = rec.last_outstanding;
    node.commit(cyc);
  }
  check(max_seen <= 2.0, "outstanding boundary: never exceeds max_outstanding=2");
  check(max_seen == 2.0, "outstanding boundary: actually reaches the cap (not trivially under-issuing)");
  check(node.has_token(), "outstanding boundary: node is holding data, not idle, while stalled");

  // Consumer now accepts everything -- all 10 values must still arrive,
  // in order, none lost/duplicated, confirming the bound didn't corrupt
  // anything while it was in effect.
  std::vector<uint32_t> received;
  for (int cyc = 30; cyc < 100 && received.size() < 10; cyc++) {
    node.begin_cycle(cyc);
    node.propagate_valid();
    Channel& out = node.outputs_mut()[0];
    out.ready = true;
    if (out.valid && out.ready) received.push_back(out.data);
    node.commit(cyc);
  }
  check(received.size() == 10, "outstanding boundary: all 10 values eventually arrive");
  for (int i = 0; i < 10; i++) {
    check(received[i] == static_cast<uint32_t>(1000 + i),
          "outstanding boundary: correct order/values after drain");
  }
  check(node.exhausted(), "outstanding boundary: exhausted after full drain");
}

void test_basic_store() {
  MemoryRegion region("R");
  AddressGenerator ag(/*x=*/{4, 1, 1, 0}, {}, {}, /*base=*/0x2000, 4);
  FixedLatencyTimingModel timing(/*latency=*/1);
  MemStoreNode node("st0", ag, &region, &timing);

  Channel src_ch;
  node.set_input(&src_ch);
  std::vector<uint32_t> to_send = {11, 22, 33, 44};
  size_t idx = 0;
  for (int cyc = 0; cyc < 10 && idx <= to_send.size(); cyc++) {
    node.begin_cycle(cyc);
    src_ch.valid = idx < to_send.size();
    if (src_ch.valid) src_ch.data = to_send[idx];
    node.propagate_ready();
    bool fired = src_ch.valid && src_ch.ready;
    node.commit(cyc);
    if (fired) idx++;
  }
  check(region.read32(0x2000) == 11, "store: word 0");
  check(region.read32(0x2004) == 22, "store: word 1");
  check(region.read32(0x2008) == 33, "store: word 2");
  check(region.read32(0x200C) == 44, "store: word 3");
  check(node.received_count() == 4, "store: received_count == 4");
}

void test_shared_region_cross_tile() {
  MemoryRegion region("shared");
  AddressGenerator st_ag(/*x=*/{4, 1, 1, 0}, {}, {}, 0x3000, 4);
  FixedLatencyTimingModel store_timing(/*latency=*/1);
  MemStoreNode store("st", st_ag, &region, &store_timing);
  Channel src_ch;
  store.set_input(&src_ch);
  std::vector<uint32_t> vals = {7, 8, 9, 10};
  size_t sidx = 0;
  for (int cyc = 0; cyc < 6 && sidx < vals.size(); cyc++) {
    store.begin_cycle(cyc);
    src_ch.valid = sidx < vals.size();
    if (src_ch.valid) src_ch.data = vals[sidx];
    store.propagate_ready();
    bool fired = src_ch.valid && src_ch.ready;
    store.commit(cyc);
    if (fired) sidx++;
  }
  check(sidx == 4, "cross-tile: all 4 stores completed");

  // A load reads from the SAME region, same addresses -- should see the
  // stored values (read-after-write via one shared MemoryRegion, exactly
  // what "named regions, shared by default" is for).
  AddressGenerator ld_ag(/*x=*/{4, 1, 1, 0}, {}, {}, 0x3000, 4);
  FixedLatencyTimingModel load_timing(/*latency=*/1);
  MemLoadNode load("ld", ld_ag, &region, 8, &load_timing);
  std::vector<uint32_t> received;
  for (int cyc = 0; cyc < 10 && received.size() < 4; cyc++) {
    load.begin_cycle(cyc);
    load.propagate_valid();
    Channel& out = load.outputs_mut()[0];
    out.ready = true;
    if (out.valid && out.ready) received.push_back(out.data);
    load.commit(cyc);
  }
  check(received.size() == 4, "cross-tile: load received all 4");
  check(received[0] == 7 && received[1] == 8 && received[2] == 9 && received[3] == 10,
        "cross-tile: load sees exactly what the store wrote (shared region)");
}

// Regression for the documented same-cycle shared-region conflict rule
// (memory-mapped-IO plan, "Known V1 limitations"): when a store and a
// load target the SAME address in the SAME simulated cycle, whichever
// node's commit() the caller runs FIRST wins -- in the real Simulator,
// that's g.nodes declaration order. Verified directly here (not via a
// declarative DOT/io-config fixture, which would need fragile hand-tuned
// cycle alignment through elastic upstream timing to force a genuine
// same-cycle collision) by driving both nodes' commit() calls ourselves,
// in both orders, for the identical address.
void test_same_cycle_conflict_ordering() {
  {
    // store.commit() before load.commit(): the load's delivery this same
    // cycle must observe the NEW value the store just wrote.
    MemoryRegion region("R");
    region.write32(0x4000, 111);  // old value
    AddressGenerator st_ag({1, 1, 1, 0}, {}, {}, 0x4000, 4);
    AddressGenerator ld_ag({1, 1, 1, 0}, {}, {}, 0x4000, 4);
    FixedLatencyTimingModel store_timing(/*latency=*/1);
    FixedLatencyTimingModel load_timing(/*latency=*/1);
    MemStoreNode store("st", st_ag, &region, &store_timing);
    MemLoadNode load("ld", ld_ag, &region, /*max_outstanding=*/1, &load_timing);

    Channel store_in;
    store.set_input(&store_in);
    store_in.valid = true;
    store_in.data = 222;  // new value

    // Cycle 0: load issues its one request (ready_cycle = 0+1 = 1).
    load.begin_cycle(0);
    load.propagate_valid();
    load.outputs_mut()[0].ready = true;
    load.commit(0);

    // Cycle 1: store writes 222 to 0x4000, THEN load's delivery (gated on
    // ready_cycle<=1) reads 0x4000 -- same cycle, store committed first.
    store.begin_cycle(1);
    store.propagate_ready();
    check(store_in.valid && store_in.ready, "same-cycle: store accepts this cycle");
    store.commit(1);  // store's commit runs FIRST
    load.begin_cycle(1);
    load.propagate_valid();
    load.outputs_mut()[0].ready = true;
    load.commit(1);  // load's delivery-read runs SECOND, in the same cycle

    // Drain the delivered value.
    load.begin_cycle(2);
    load.propagate_valid();
    Channel& out = load.outputs_mut()[0];
    check(out.valid, "same-cycle (store-first): a value is ready to drain");
    check(out.data == 222,
          "same-cycle (store-first): load observes the NEW value (store committed first)");
  }
  {
    // load.commit() before store.commit(): the load's delivery this same
    // cycle must observe the OLD value (store hasn't written yet).
    MemoryRegion region("R");
    region.write32(0x4000, 111);  // old value
    AddressGenerator st_ag({1, 1, 1, 0}, {}, {}, 0x4000, 4);
    AddressGenerator ld_ag({1, 1, 1, 0}, {}, {}, 0x4000, 4);
    FixedLatencyTimingModel store_timing(/*latency=*/1);
    FixedLatencyTimingModel load_timing(/*latency=*/1);
    MemStoreNode store("st", st_ag, &region, &store_timing);
    MemLoadNode load("ld", ld_ag, &region, /*max_outstanding=*/1, &load_timing);

    Channel store_in;
    store.set_input(&store_in);
    store_in.valid = true;
    store_in.data = 222;

    load.begin_cycle(0);
    load.propagate_valid();
    load.outputs_mut()[0].ready = true;
    load.commit(0);

    load.begin_cycle(1);
    load.propagate_valid();
    load.outputs_mut()[0].ready = true;
    load.commit(1);  // load's delivery-read runs FIRST, in the same cycle
    store.begin_cycle(1);
    store.propagate_ready();
    store.commit(1);  // store's commit runs SECOND

    load.begin_cycle(2);
    load.propagate_valid();
    Channel& out = load.outputs_mut()[0];
    check(out.valid, "same-cycle (load-first): a value is ready to drain");
    check(out.data == 111,
          "same-cycle (load-first): load observes the OLD value (ran before the store committed)");
  }
}

void test_out_of_order_delivery() {
  MemoryRegion region("R");
  region.write32(0x100, 111);
  region.write32(0x200, 222);

  // word_bytes=1 so current_addr() = iter_x*ld + base directly: 0x100,
  // then 0x200.
  AddressGenerator ag(/*x=*/{2, 1, 0x100, 0}, {}, {}, /*base=*/0x100, /*word_bytes=*/1);
  OutOfOrderTimingModel timing;
  MemLoadNode node("ld_oo", ag, &region, /*max_outstanding=*/2, &timing);

  // Cycle 0: issue the first request (addr 0x100).
  node.begin_cycle(0);
  node.propagate_valid();
  node.outputs_mut()[0].ready = true;
  node.commit(0);

  // Cycle 1: issue the second request (addr 0x200). Both are now
  // in-flight inside `timing`, in issue order [0x100, 0x200].
  node.begin_cycle(1);
  node.propagate_valid();
  node.outputs_mut()[0].ready = true;
  node.commit(1);

  // Complete them in REVERSE of issue order: 0x200 first, 0x100 second.
  timing.complete_all_reverse();

  std::vector<uint32_t> received;
  for (int cyc = 2; cyc < 10 && received.size() < 2; cyc++) {
    node.begin_cycle(cyc);
    node.propagate_valid();
    Channel& out = node.outputs_mut()[0];
    out.ready = true;
    if (out.valid && out.ready) received.push_back(out.data);
    node.commit(cyc);
  }
  check(received.size() == 2, "out-of-order: both values eventually arrive");
  check(received.size() == 2 && received[0] == 111,
        "out-of-order: first-issued (0x100) delivered FIRST despite completing SECOND");
  check(received.size() == 2 && received[1] == 222,
        "out-of-order: second-issued (0x200) delivered SECOND despite completing FIRST");
}

int main() {
  test_basic_load();
  test_outstanding_counter_boundary();
  test_basic_store();
  test_shared_region_cross_tile();
  test_same_cycle_conflict_ordering();
  test_out_of_order_delivery();
  std::printf("MemLoadNode/MemStoreNode unit test: %d checks passed\n", checks);
  return 0;
}
