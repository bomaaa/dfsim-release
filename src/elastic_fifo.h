#pragma once
#include <cstdint>
#include <deque>
#include <optional>

#include "primitives.h"

// The one reusable primitive (§2.2): an N-slot elastic FIFO. depth=1 is
// exactly the Elastic Register (ER) described in the spec; every stateful
// node (Source's internal slot, Buffer, and each ALU pipeline stage) is one
// or a chain of these.
//
// Extension beyond the base spec: an optional `initial` value pre-seeds the
// FIFO as already-occupied at construction time. Nothing in §2.2/§4.1
// provides a way to give a stateful node a starting value, but a feedback
// loop (§9.5's accumulator) structurally cannot bootstrap without one --
// every stateful node starts empty, and the fan-in/out rules (§3) leave no
// legal way to merge an external seed with the loop's own feedback data.
// See buffer_node.h for where this is surfaced as a DOT attribute.
class ElasticFifo {
 public:
  explicit ElasticFifo(int depth, std::optional<uint32_t> initial = std::nullopt,
                       FifoImpl impl = FifoImpl::AcceptOnDequeue)
      : depth_(depth), impl_(impl) {
    if (initial) buf_.push_back(*initial);
  }

  bool valid_out() const { return !buf_.empty(); }
  uint32_t front() const { return buf_.front(); }
  int count() const { return static_cast<int>(buf_.size()); }
  int depth() const { return depth_; }
  FifoImpl impl() const { return impl_; }

  // ready_out is the downstream neighbor's ready_in (supplied by the
  // caller). The rule depends on the implementation (primitives.h):
  //   AcceptOnDequeue   count < N || (count == N && fired_out), where
  //                     fired_out = valid_out && ready_out
  //   StopWhenFull      count < N (a full FIFO can't take a token in the
  //                     cycle it dequeues: depth 1 runs at half rate)
  //   FollowDownstream  ready_out, whatever the occupancy (the stop signal
  //                     passes straight through, as in an elastic register
  //                     with stop_upstream = stop_downstream)
  bool ready_in(bool ready_out) const {
    bool full = count() >= depth_;
    switch (impl_) {
      case FifoImpl::StopWhenFull:
        return !full;
      case FifoImpl::FollowDownstream:
        return ready_out;
      case FifoImpl::AcceptOnDequeue:
        break;
    }
    bool fired_out = valid_out() && ready_out;
    return !full || fired_out;
  }

  // Phase C: apply the already-settled fired_in/fired_out decision for this
  // cycle. Pop-then-push preserves FIFO order and correctly handles the
  // fired_in && fired_out same-cycle case (full throughput).
  void commit(bool fired_in, bool fired_out, uint32_t data_in) {
    if (fired_out) buf_.pop_front();
    if (fired_in) buf_.push_back(data_in);
  }

 private:
  int depth_;
  FifoImpl impl_;
  std::deque<uint32_t> buf_;
};
