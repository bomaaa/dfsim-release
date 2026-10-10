#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

class StatsRecorder;  // stats.h; only ever used behind collect_stats() below

// One elastic edge: a 32-bit wire bundle (§2.1). Physically stored inside the
// producer node's `outputs` vector (one Channel per outbound edge), but the
// `ready` field is conceptually driven by the consumer: the consumer's
// propagate_ready() writes into it every Phase-B iteration.
struct Channel {
  uint32_t data = 0;
  bool valid = false;
  bool ready = false;
};

// Abstract node interface (§7.1). Every cycle is evaluated in the three
// strictly-ordered phases from §5: propagate_valid (A), propagate_ready
// (B, called repeatedly to a fixed point), commit (C).
class Node {
 public:
  explicit Node(std::string name) : name_(std::move(name)) {}
  virtual ~Node() = default;

  // Called once per cycle, before Phase A, with the cycle about to run.
  // Default no-op; a node opts in only if its behavior is cycle-dependent
  // (currently just SinkNode's optional backpressure-injection stall, a
  // diagnostic feature -- see sink_node.h).
  virtual void begin_cycle(uint64_t /*cycle*/) {}

  virtual void propagate_valid() = 0;
  // Recompute ready_in for every input port this node owns, from each
  // neighbor's *current* ready value. Returns true iff any input channel's
  // ready field changed this call (used to detect Phase-B convergence).
  virtual bool propagate_ready() = 0;
  virtual void commit(uint64_t cycle) = 0;

  // True for source/buffer/alu (anything with L/depth >= 1); false for
  // fork/sink. Used by the combinational-loop check (§6.2).
  virtual bool is_stateful() const = 0;

  // True iff this node currently holds a token (valid_out==true for
  // combinational nodes, occupied/count>0 for stateful ones). Used for the
  // drain-based termination check (§6.3) and the stuck-node deadlock report.
  virtual bool has_token() const = 0;

  // True iff this node will never again produce a new token on its own
  // (no backing data/addresses left to generate) -- used by the
  // drain-based termination check (§6.3) alongside has_token(). Default
  // true: "never blocks the drain check," correct for every node kind
  // that doesn't originate data (buffer/fork/alu/const/sink all just
  // relay or consume what reaches them). SourceNode and MemLoadNode
  // override this with their real "do I still have more to generate"
  // logic. Mirrors is_fork() below in shape (a virtual with a sensible
  // default, read by exactly the one piece of logic that needs it).
  virtual bool exhausted() const { return true; }

  // True only for ForkNode. Used by the generic Phase-A topo-order builder
  // (topology.h): edges into a Fork are the only Phase-A ordering
  // dependency (§5 Phase A) -- every other node's valid_out is a pure
  // function of its own committed state.
  virtual bool is_fork() const { return false; }

  // --stats only (src/stats.h): called once per cycle, at the same point
  // CsvTraceSink/VcdTraceSink sample (after Phase B settles, before Phase
  // C commits), so valid/ready reflect this cycle's fully-settled
  // handshake. Default no-op -- a node type opts in by overriding this to
  // read its own state (which is why this is a virtual callback rather
  // than something computed from outside via public getters: e.g.
  // AluNode's per-operand valid/ready and internal pipeline occupancy are
  // private, and should stay that way). Never called at all unless
  // --stats/--stats-out is passed, so there is zero cost otherwise.
  virtual void collect_stats(StatsRecorder&) const {}

  // --trace/--vcd only (src/trace_csv.cpp, src/trace_vcd.cpp): this node's
  // own view of each of its input port(s), labeled for display (e.g.
  // AluNode: "in_a"/"in_b"/"in_c"; Buffer/Fork/Sink: "in"). Every returned
  // Channel* is owned by some OTHER node (the producer) and already
  // appears once in that producer's own outputs_ -- tracing it again here
  // is a deliberate duplication, so a multi-operand consumer's operands
  // (or a sink's finally-received value) show up grouped under its OWN
  // name in a trace/waveform, not only under whichever producer happens to
  // drive them. Default empty -- a node with no inputs (Source, Const) has
  // nothing to add.
  virtual std::vector<std::pair<std::string, const Channel*>> input_ports() const { return {}; }

  // Phase-B setup: optimistically reset every owned output channel's ready
  // to true before the fixed-point iteration begins (§5 Phase B, step 1).
  void reset_ready_outputs() {
    for (auto& c : outputs_) c.ready = true;
  }

  const std::string& name() const { return name_; }
  std::vector<Channel>& outputs_mut() { return outputs_; }
  const std::vector<Channel>& outputs_view() const { return outputs_; }

 protected:
  std::string name_;
  std::vector<Channel> outputs_;
};
