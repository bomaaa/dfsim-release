// Regression test for a real bug found while building the mapped-CGRA
// importer's --keep-wires mode (which reuses ForkNode(fanout=1) as a
// zero-latency wire -- see fork_node.h): ForkNode::has_token() used to
// read in_->valid directly, a Channel field only refreshed by the
// *producer's* next propagate_valid() call. Right after a commit --
// exactly when the termination check (§6.3) runs -- that field still
// holds the value from the cycle that just finished, not yet reflecting
// a producer that just drained in that same commit. This added exactly
// one extra cycle before a chain of fanout=1 forks was detected as
// drained, regardless of chain length (every fork in the chain drains
// together in one commit, so only the last one's stale read mattered).
//
// Fixed by making ForkNode::has_token() always return false: Fork is
// purely combinational with no state of its own, and can't drain (its
// own ready_in to its upstream) until every branch has caught up, so its
// upstream producer's own occupancy -- and thus its own has_token() --
// is necessarily still true for as long as anything is really pending;
// Fork itself never needs to report anything independently.
//
// This constructs nodes directly (bypassing DOT/Graph, whose fork
// validation requires >=2 outbound edges -- exactly the degenerate
// fanout=1 case this bug needed) and asserts a chain of 0/1/2/4/8 forks
// between a buffer and a sink all drain in the identical cycle count as
// a direct connection, for the same single token.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "../src/buffer_node.h"
#include "../src/fork_node.h"
#include "../src/sink_node.h"
#include "../src/source_node.h"

namespace {

int checks = 0;
void check(bool cond, const char* msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg);
    std::abort();
  }
}

// The exact Phase A/B/C + termination loop Simulator::run uses, but
// operating on plain vectors (no Graph, whose constructor is private).
uint64_t run(std::vector<Node*>& nodes, std::vector<Node*>& topo_order,
             std::vector<SourceNode*>& sources) {
  uint64_t cycle = 0;
  for (;;) {
    for (Node* n : topo_order) n->propagate_valid();
    for (Node* n : nodes) n->reset_ready_outputs();
    bool changed = true;
    size_t passes = 0;
    while (changed && passes < nodes.size()) {
      changed = false;
      for (Node* n : nodes) {
        if (n->propagate_ready()) changed = true;
      }
      passes++;
    }
    for (Node* n : nodes) n->commit(cycle);
    cycle++;
    bool all_exhausted = true;
    for (SourceNode* s : sources) {
      if (!s->exhausted()) all_exhausted = false;
    }
    bool no_tokens = true;
    for (Node* n : nodes) {
      if (n->has_token()) no_tokens = false;
    }
    if (all_exhausted && no_tokens) return cycle;
    if (cycle > 1000) return 0;  // deadlock -- test will fail the cycle-count check below
  }
}

uint64_t drain_cycles_with_fork_chain(int n_forks) {
  std::vector<std::unique_ptr<Node>> owned;
  std::vector<Node*> nodes, topo_order;
  std::vector<SourceNode*> sources;

  auto src = std::make_unique<SourceNode>("src", std::vector<uint32_t>{0x3F800000});
  sources.push_back(src.get());
  nodes.push_back(src.get());
  topo_order.push_back(src.get());

  auto buf = std::make_unique<BufferNode>("buf", 1);
  buf->set_input(&src->outputs_mut()[0]);
  nodes.push_back(buf.get());
  topo_order.push_back(buf.get());

  Node* tail = buf.get();
  std::vector<std::unique_ptr<ForkNode>> forks;
  for (int i = 0; i < n_forks; ++i) {
    auto fk = std::make_unique<ForkNode>("fork" + std::to_string(i), 1);
    fk->set_input(&tail->outputs_mut()[0]);
    nodes.push_back(fk.get());
    topo_order.push_back(fk.get());
    tail = fk.get();
    forks.push_back(std::move(fk));
  }

  auto snk = std::make_unique<SinkNode>("snk", "tests/fork_chain_dummy_out.hex", -1);
  snk->set_input(&tail->outputs_mut()[0]);
  nodes.push_back(snk.get());

  owned.push_back(std::move(src));
  owned.push_back(std::move(buf));
  for (auto& fk : forks) owned.push_back(std::move(fk));
  owned.push_back(std::move(snk));

  return run(nodes, topo_order, sources);
}

}  // namespace

int main() {
  uint64_t baseline = drain_cycles_with_fork_chain(0);
  check(baseline > 0, "direct connection (0 forks) must drain, not deadlock");
  for (int n_forks : {1, 2, 4, 8}) {
    uint64_t c = drain_cycles_with_fork_chain(n_forks);
    check(c == baseline, "a chain of fanout=1 forks must drain in the identical cycle count "
                          "as a direct connection, regardless of chain length");
  }
  std::remove("tests/fork_chain_dummy_out.hex");
  std::printf("fork chain drain-timing test: %d checks passed (baseline=%llu cycles)\n", checks,
              static_cast<unsigned long long>(baseline));
  return 0;
}
