#pragma once
#include <cstdint>
#include <string>

#include "node.h"

// opcode=const: an extension beyond the base spec (DOT attribute
// `constVal=<decimal uint32 bit pattern>`), needed for graphs like FFT
// twiddle-factor constants that must be available every time a consuming
// op fires, not just once. Unlike Source (a file-fed ER that drains and
// eventually goes empty forever), a const node is purely combinational and
// perpetually valid, like a hardwired constant driver in real hardware --
// zero latency, no internal state, valid_out is always true, and it never
// "exhausts". Structurally it's a 0-input/1-output node exactly like
// Source, so it plugs into the same fan-out (via Fork) and validation
// rules with no special-casing needed there.
//
// has_token() deliberately always returns false: a const isn't a token in
// flight that needs to drain for the graph to be considered done (see
// Simulator's termination check, §6.3) -- it's a permanent driver, not
// data in transit. If it counted, no graph containing a const node could
// ever report a clean drain, and the deadlock diagnostic would spam every
// const node on every genuine deadlock as if it were "stuck", which it
// trivially and uninformatively always is.
class ConstNode : public Node {
 public:
  ConstNode(std::string name, uint32_t value) : Node(std::move(name)), value_(value) {
    outputs_.resize(1);
  }

  void propagate_valid() override {
    outputs_[0].valid = true;
    outputs_[0].data = value_;
  }
  bool propagate_ready() override { return false; }  // no input side
  void commit(uint64_t /*cycle*/) override {}         // no state to update
  bool is_stateful() const override { return false; }
  bool has_token() const override { return false; }
  // Defined in const_node.cpp, not inline here: needs stats.h, which (via
  // graph.h) would otherwise create a header include cycle back through
  // this header (graph.h includes const_node.h directly).
  void collect_stats(StatsRecorder& rec) const override;

 private:
  uint32_t value_;
};
