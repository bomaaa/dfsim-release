#pragma once
#include <vector>

#include "node.h"

// §2.3, corrected: a literal "valid_out[i] = valid_in every cycle, no
// internal state" Fork lets a fast branch re-consume the same held token on
// every cycle it waits for a slower sibling branch (each such cycle is a
// genuine valid&&ready transfer per §2.1, and a Sink appends on every
// fired_in per §2.3) -- producing silent duplicate deliveries whenever
// branches have unequal readiness. This is exactly what §9.4's test is
// meant to catch.
//
// Fix: track a per-branch "already sent this token" bit. A branch stops
// presenting valid once it has captured the current token; the fork's own
// ready_in (to its upstream) only asserts once *every* branch has either
// already captured it or captures it this cycle, at which point all sent
// bits reset together for the next token. This preserves Fork's 0-cycle
// pass-through latency (a fresh token is still visible to every ready
// branch the very cycle it arrives) and its inability to break a
// combinational loop (is_stateful() stays false, §6.2) -- only the
// duplicate-delivery bug is fixed.
class ForkNode : public Node {
 public:
  ForkNode(std::string name, int fanout);

  void propagate_valid() override;
  bool propagate_ready() override;
  void commit(uint64_t cycle) override;
  bool is_stateful() const override { return false; }
  bool is_fork() const override { return true; }

  // Always false: Fork is purely combinational with no state of its own,
  // so it never represents an independent "token in flight" that its
  // upstream producer doesn't already, correctly account for. Fork can't
  // drain (its ready_in to its own upstream) until *every* branch has
  // caught up, so as long as any branch is still pending, the upstream
  // producer's own occupancy -- and thus its own has_token() -- is
  // necessarily still true too; there's nothing left for Fork itself to
  // report.
  //
  // This also sidesteps a real bug the earlier version had: had_token()
  // used to read in_->valid directly, a Channel field that's only
  // refreshed by the *producer's* next propagate_valid() call (Phase A).
  // Right after a commit -- exactly when the termination check (§6.3)
  // runs -- that field still holds the value from the cycle that just
  // finished, not yet reflecting a producer that just drained in that
  // same commit. For a chain of fanout=1 forks (the mapped-CGRA importer,
  // --keep-wires) every fork in the chain drains together in one commit
  // (each is 0-latency), so only the *last* one's stale read mattered --
  // adding exactly one extra cycle before the drain was detected,
  // regardless of chain length. Always returning false is not a
  // workaround for that bug; it's the actually-correct semantics once you
  // account for what Fork's readiness rule already guarantees about its
  // upstream.
  bool has_token() const override { return false; }
  void collect_stats(StatsRecorder& rec) const override;
  std::vector<std::pair<std::string, const Channel*>> input_ports() const override {
    return {{"in", in_}};
  }

  void set_input(Channel* in) { in_ = in; }

 private:
  Channel* in_ = nullptr;
  std::vector<bool> sent_;
};
