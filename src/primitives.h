#pragma once
#include <map>
#include <ostream>
#include <string>
#include <vector>

// Selectable primitive implementations (--primitives). Different elastic
// CGRA RTLs build the same kinds of graph elements (FIFOs, forks, function
// units) with different handshake behavior; the loaders decide what ROLE a
// node plays (from the netlist structure, never from guessing behavior out
// of its name), and a PrimitiveSet decides which implementation each role
// gets. Architecture differences (where buffers sit, switch boxes vs
// crossbars) are graph structure and live in the loaders, not here.
//
// Roles:
//   buffer   a multi-slot FIFO: own-dialect type=buffer, CGRA-ME bufferN
//   reg      a single-slot elastic register: CGRA-ME `reg` (IO registers)
//   fork     eager fork with per-branch sent bits
//   fu       function-unit pipeline behind its operand join
// plus a per-op latency table (fu_latency) applied wherever an op's
// latency isn't given explicitly (node latency= attribute, --fu-config).

// Full-FIFO ready rule of a buffer/reg.
enum class FifoImpl {
  AcceptOnDequeue,   // ready = !full || dequeuing this cycle (dfsim's original rule)
  StopWhenFull,      // ready = !full only (fwft_fifo stop=full, Chisel Queue pipe=false, skid buffer)
  FollowDownstream,  // ready = downstream ready, whatever the occupancy (stop passes straight through)
};

enum class ForkImpl {
  Combinational,  // 0-cycle eager fork, sent bits (CGRA-ME crossbar fork)
  Registered,     // 1-slot register + eager fork, refills the cycle it empties (Chi-GRA SB input)
};

enum class FuImpl {
  PerStageElastic,  // chain of 1-slot elastic stages; stalls per stage, bubbles collapse
  StallAll,         // shift register with one enable = downstream ready (stop passes straight through)
  StallAllBubble,   // as StallAll, but also advances while the last stage is empty
};

struct PrimitiveSet {
  std::string name = "dfsim";
  FifoImpl buffer = FifoImpl::AcceptOnDequeue;
  FifoImpl reg = FifoImpl::AcceptOnDequeue;
  int reg_depth = 1;  // slots of a `reg` (RIKEN_Batch's IO register is a data + skid register: 2)
  ForkImpl fork = ForkImpl::Combinational;
  FuImpl fu = FuImpl::PerStageElastic;
  std::map<std::string, int> fu_latency;  // mnemonic -> latency; empty = alu_ops.cpp defaults

  // Latency of `mnemonic` under this set, or `fallback` if the table
  // doesn't list it.
  int latency_of(const std::string& mnemonic, int fallback) const {
    auto it = fu_latency.find(mnemonic);
    return it == fu_latency.end() ? fallback : it->second;
  }

  void describe(std::ostream& out) const;  // one line, for --stats provenance
};

// A built-in preset name or a preset file. File format, one entry per line,
// '#' comments:
//   base   <preset name>          (optional, first; default "dfsim")
//   buffer|reg <accept_on_dequeue|stop_when_full|follow_downstream>
//   reg_depth <slots >= 1>
//   fork   <combinational|registered>
//   fu     <per_stage|stall_all|stall_all_bubble>
//   lat    <mnemonic> <latency>
// Throws LoadError on an unknown preset, a bad line or an unknown value.
PrimitiveSet load_primitive_set(const std::string& name_or_path);

std::vector<std::string> builtin_preset_names();

// Per-node override (own DOT dialect `impl=`): parse a value for one role.
// Throws LoadError naming `node` on a value not valid for that role.
FifoImpl parse_fifo_impl(const std::string& v, const std::string& node);
ForkImpl parse_fork_impl(const std::string& v, const std::string& node);
FuImpl parse_fu_impl(const std::string& v, const std::string& node);

const char* to_string(FifoImpl v);
const char* to_string(ForkImpl v);
const char* to_string(FuImpl v);
