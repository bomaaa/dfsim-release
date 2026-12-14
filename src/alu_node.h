#pragma once
#include <vector>

#include "alu_ops.h"
#include "elastic_fifo.h"
#include "node.h"
#include "primitives.h"

// §2.5, generalized to N operands (N = 1, 2, or 3 -- unary, binary, or fma's
// ternary): an L-deep chain of ElasticFifo(depth=1) stages. On the cycle
// every operand is present and stage 0 is free (the "join" fire, §2.4:
// fire = AND_i valid_i && ready_out), the result is computed immediately
// and injected into stage 0; it then just rides the chain like any ER
// pipeline, giving correct stall-from-the-tail-backward backpressure and
// full 1-token/cycle throughput.
//
// Join synchronization generalizes cleanly from the spec's binary case: port
// i's readiness is gated on every *other* operand also being valid this
// cycle (ready_i = stage0_ready && AND_{j != i} valid_j), which for N=1
// collapses back to the plain unary ready_in = stage0_ready.
//
// That per-stage chain is FuImpl::PerStageElastic (primitives.h), dfsim's
// original model. FuImpl::StallAll / StallAllBubble model a fixed-latency
// pipeline with one clock enable (a shift register, as real FP cores are
// built): every stage advances together when `advance` holds and none
// moves otherwise, so bubbles inside the pipeline never collapse.
//   StallAll        advance = ready_out (stop passes straight through,
//                   even with the last stage empty)
//   StallAllBubble  advance = ready_out || last stage empty
// The join fires into stage 0 only on a cycle the pipeline advances.
class AluNode : public Node {
 public:
  AluNode(std::string name, Op op, int arity, int latency, FuImpl impl = FuImpl::PerStageElastic);

  void propagate_valid() override;
  bool propagate_ready() override;
  void commit(uint64_t cycle) override;
  bool is_stateful() const override { return true; }
  bool has_token() const override;
  void collect_stats(StatsRecorder& rec) const override;
  std::vector<std::pair<std::string, const Channel*>> input_ports() const override;

  // index is 0-based (DOT port=a/b/c maps to index 0/1/2).
  void set_input(int index, Channel* c) { inputs_[index] = c; }

  // Introspection only (--stats' node classification/report labeling, and
  // src/reconvergence.cpp's static per-hop cost accounting); not used by
  // the handshake logic itself.
  Op op() const { return op_; }
  int arity() const { return arity_; }
  int latency() const { return static_cast<int>(pipeline_.size()); }
  FuImpl impl() const { return impl_; }

 private:
  // Recomputes each stage's ready_in from tail (out_.ready) to head, given
  // the currently-settled output-channel ready. Pure function of current
  // state + out_.ready; safe to call repeatedly (Phase B) or once more at
  // commit time once out_.ready is finally settled.
  std::vector<bool> stage_ready_chain() const;
  bool advance() const;  // StallAll*: does the whole pipeline move this cycle

  Op op_;
  int arity_;
  FuImpl impl_;
  std::vector<ElasticFifo> pipeline_;
  std::vector<Channel*> inputs_;
};
