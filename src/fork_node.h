#pragma once
#include <vector>

#include "node.h"
#include "primitives.h"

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
//
// ForkImpl::Registered (primitives.h) puts a 1-slot register in front of
// the same eager fork: branches see the REGISTERED token (1 cycle
// latency), and the slot refills in the same cycle its last pending
// branch takes the token (ready_in = empty || every branch done or
// firing now). It is stateful and its valid_out depends only on its own
// state, so it is neither a combinational node for the loop check nor a
// Phase-A ordering dependency (is_fork() false). Not equivalent to a
// combinational fork behind a depth-1 FIFO, which could only refill
// after the FIFO's own dequeue rule allows it.
class ForkNode : public Node {
 public:
  ForkNode(std::string name, int fanout, ForkImpl impl = ForkImpl::Combinational);

  void propagate_valid() override;
  bool propagate_ready() override;
  void commit(uint64_t cycle) override;
  bool is_stateful() const override { return impl_ == ForkImpl::Registered; }
  bool is_fork() const override { return impl_ == ForkImpl::Combinational; }
  ForkImpl impl() const { return impl_; }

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
  // (Registered: the slot is a real token in flight, so it reports it.)
  bool has_token() const override { return impl_ == ForkImpl::Registered && slot_valid_; }
  void collect_stats(StatsRecorder& rec) const override;
  std::vector<std::pair<std::string, const Channel*>> input_ports() const override {
    return {{"in", in_}};
  }

  void set_input(Channel* in) { in_ = in; }

 private:
  bool all_branches_done() const;  // every branch already sent or taking the token now

  ForkImpl impl_;
  Channel* in_ = nullptr;
  std::vector<bool> sent_;
  bool slot_valid_ = false;  // Registered only
  uint32_t slot_data_ = 0;
};
