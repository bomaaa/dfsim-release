#pragma once
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "graph.h"
#include "node.h"
#include "trace.h"

// --vcd: standard VCD (Value Change Dump) waveform export -- the extension
// point named in §10. One `valid`/`ready` bit plus a 32-bit `data` vector
// per channel, grouped into a $scope per node, plus a synthetic `clk` that
// toggles once per cycle and a 64-bit `cycle` counter (both at the
// top-level `dfsim` scope) so viewers (gtkwave, surfer, ...) show values
// sampled at each rising edge and can read off the exact cycle number
// directly from the waveform.
//
// Every node's OUTPUT channel(s) are traced under its own scope (named
// bare "valid"/"ready"/"data", or suffixed "_N" for a multi-output node
// like a fork), same as always. Additionally, every node's INPUT
// channel(s) (Node::input_ports(), node.h) are traced under that SAME
// scope too, named "valid_<label>"/"ready_<label>"/"data_<label>" (e.g.
// an AluNode's "data_in_a") -- a deliberate duplication of the same
// underlying Channel already traced once under its producer's own scope,
// so a multi-operand consumer's operands (or a sink's received value) are
// all visible grouped under its own module, without having to go find
// whatever producer happens to drive each one.
//
// After the initial $dumpvars, only actually-changed signals are emitted
// each cycle (clk and cycle change every cycle by construction, so they're
// always re-emitted; valid/ready/data are emitted only when they actually
// differ from last cycle), per standard VCD practice. Since the same
// Channel can now back more than one declared signal (once as an output,
// once per consumer as an input), change-detection state is kept per
// *signal*, not per Channel -- see `Signal` below.
class VcdTraceSink : public TraceObserver {
 public:
  VcdTraceSink(const std::string& path, Graph& g);
  void log_cycle(uint64_t cycle, Graph& g) override;

 private:
  struct SigIds {
    std::string valid_id, ready_id, data_id;
  };
  struct LastValue {
    uint32_t data;
    bool valid, ready;
  };
  struct Signal {
    const Channel* ch;
    SigIds ids;
    LastValue last;
    bool has_last = false;
  };

  std::string alloc_id();
  // Declares one channel's valid/ready/data VCD vars (named from `name`)
  // and registers it for per-cycle dumping.
  void declare_signal(const Channel* ch, const std::string& name);
  void dump_signal(Signal& sig, bool force_all);

  std::ofstream out_;
  int next_id_counter_ = 0;
  std::string clk_id_;
  std::string cycle_id_;
  std::vector<Signal> signals_;
  bool wrote_initial_ = false;
};
