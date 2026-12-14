#include "primitives.h"

#include <fstream>
#include <sstream>

#include "alu_ops.h"
#include "errors.h"

namespace {

struct Preset {
  const char* name;
  const char* summary;
  PrimitiveSet (*make)();
};

// dfsim's original behavior, bit-for-bit (the default; the existing mapped
// RIKEN_Batch results were produced with it).
PrimitiveSet make_dfsim() { return PrimitiveSet{}; }

// Vanilla CGRA-ME elastic_RIKEN (upstream master): fwft_fifo buffers
// (stop = full), IO elastic registers whose stop passes straight through,
// combinational eager forks, and a FU pipeline with one stall domain
// (stop_upstream = stop_downstream). Latencies from the FP wrapper's
// register taps. Calibrated against its RTL (calibration/cgrame-vanilla).
PrimitiveSet make_cgrame_vanilla() {
  PrimitiveSet p;
  p.name = "cgrame-vanilla";
  p.buffer = FifoImpl::StopWhenFull;
  p.reg = FifoImpl::FollowDownstream;
  p.fork = ForkImpl::Combinational;
  p.fu = FuImpl::StallAll;
  p.fu_latency = {{"fadd", 3}, {"fsub", 3}, {"fmul", 6}, {"fdiv", 15}, {"fsqrt", 10}, {"sqrt", 10}};
  return p;
}

// Chi-GRA (Chisel elastic CGRA): link skids and operand/result FIFOs are
// ready = !full; the single-token register (the mapper-visible `reg` op)
// accepts while it dequeues; switch-box inputs are registered forks; FUs
// stall as one but advance while their last stage is empty. Latencies equal
// the alu_ops.cpp defaults. Calibrated against its RTL (traces not in this
// repository).
PrimitiveSet make_chigra() {
  PrimitiveSet p;
  p.name = "chigra";
  p.buffer = FifoImpl::StopWhenFull;
  p.reg = FifoImpl::AcceptOnDequeue;
  p.fork = ForkImpl::Registered;
  p.fu = FuImpl::StallAllBubble;
  return p;
}

// CGRA-ME RIKEN_Batch (dfsim/cgra-me 63658531), calibrated against its RTL
// (calibration/cgrame-riken-batch, 72 traces): bufferN is a fwft_fifo with
// stop = full; the IO `reg` (cgrame_elastic_register) is a data + skid
// register whose stop is the skid's valid, i.e. 2 slots, ready = !full;
// the FPUnit_Riken wrapper is one valid shift register advancing only when
// !stop_downstream (stall_all); combinational eager forks; latencies equal
// the alu_ops.cpp defaults.
PrimitiveSet make_riken_batch() {
  PrimitiveSet p;
  p.name = "cgrame-riken-batch";
  p.buffer = FifoImpl::StopWhenFull;
  p.reg = FifoImpl::StopWhenFull;
  p.reg_depth = 2;
  p.fork = ForkImpl::Combinational;
  p.fu = FuImpl::StallAll;
  return p;
}

const Preset kPresets[] = {
    {"dfsim", "original dfsim primitives (default)", make_dfsim},
    {"cgrame-riken-batch", "CGRA-ME RIKEN_Batch (dfsim/cgra-me), RTL-calibrated", make_riken_batch},
    {"cgrame-vanilla", "upstream CGRA-ME elastic_RIKEN, RTL-calibrated", make_cgrame_vanilla},
    {"chigra", "Chi-GRA Chisel elastic CGRA, RTL-calibrated", make_chigra},
};

const Preset* find_preset(const std::string& name) {
  for (const auto& p : kPresets) {
    if (name == p.name) return &p;
  }
  return nullptr;
}

std::string preset_list() {
  std::string s;
  for (const auto& p : kPresets) s += std::string(s.empty() ? "" : ", ") + p.name;
  return s;
}

}  // namespace

FifoImpl parse_fifo_impl(const std::string& v, const std::string& node) {
  if (v == "accept_on_dequeue") return FifoImpl::AcceptOnDequeue;
  if (v == "stop_when_full") return FifoImpl::StopWhenFull;
  if (v == "follow_downstream") return FifoImpl::FollowDownstream;
  throw LoadError(node + ": unknown FIFO implementation '" + v +
                  "' (accept_on_dequeue, stop_when_full, follow_downstream)");
}

ForkImpl parse_fork_impl(const std::string& v, const std::string& node) {
  if (v == "combinational") return ForkImpl::Combinational;
  if (v == "registered") return ForkImpl::Registered;
  throw LoadError(node + ": unknown fork implementation '" + v + "' (combinational, registered)");
}

FuImpl parse_fu_impl(const std::string& v, const std::string& node) {
  if (v == "per_stage") return FuImpl::PerStageElastic;
  if (v == "stall_all") return FuImpl::StallAll;
  if (v == "stall_all_bubble") return FuImpl::StallAllBubble;
  throw LoadError(node + ": unknown FU implementation '" + v + "' (per_stage, stall_all, stall_all_bubble)");
}

const char* to_string(FifoImpl v) {
  switch (v) {
    case FifoImpl::AcceptOnDequeue: return "accept_on_dequeue";
    case FifoImpl::StopWhenFull: return "stop_when_full";
    case FifoImpl::FollowDownstream: return "follow_downstream";
  }
  return "?";
}

const char* to_string(ForkImpl v) {
  return v == ForkImpl::Combinational ? "combinational" : "registered";
}

const char* to_string(FuImpl v) {
  switch (v) {
    case FuImpl::PerStageElastic: return "per_stage";
    case FuImpl::StallAll: return "stall_all";
    case FuImpl::StallAllBubble: return "stall_all_bubble";
  }
  return "?";
}

void PrimitiveSet::describe(std::ostream& out) const {
  out << "primitives " << name << ": buffer=" << to_string(buffer) << " reg=" << to_string(reg);
  if (reg_depth != 1) out << " reg_depth=" << reg_depth;
  out << " fork=" << to_string(fork) << " fu=" << to_string(fu);
  if (!fu_latency.empty()) {
    out << " lat";
    for (const auto& [m, l] : fu_latency) out << " " << m << "=" << l;
  }
}

std::vector<std::string> builtin_preset_names() {
  std::vector<std::string> v;
  for (const auto& p : kPresets) v.push_back(p.name);
  return v;
}

PrimitiveSet load_primitive_set(const std::string& name_or_path) {
  if (const Preset* p = find_preset(name_or_path)) return p->make();

  std::ifstream in(name_or_path);
  if (!in) {
    throw LoadError("--primitives: '" + name_or_path + "' is neither a built-in preset (" + preset_list() +
                    ") nor a readable file");
  }
  PrimitiveSet set = make_dfsim();
  set.name = name_or_path;
  std::string raw_line;
  int lineno = 0;
  bool seen_entry = false;
  while (std::getline(in, raw_line)) {
    lineno++;
    std::istringstream iss(raw_line.substr(0, raw_line.find('#')));
    std::string key;
    if (!(iss >> key)) continue;
    std::string where = "--primitives '" + name_or_path + "' line " + std::to_string(lineno);
    std::string value;
    if (!(iss >> value)) throw LoadError(where + ": '" + key + "' needs a value");
    if (key == "base") {
      if (seen_entry) throw LoadError(where + ": 'base' must come before every other entry");
      const Preset* p = find_preset(value);
      if (!p) throw LoadError(where + ": unknown base preset '" + value + "' (" + preset_list() + ")");
      set = p->make();
      set.name = name_or_path + " (base " + value + ")";
    } else if (key == "buffer") {
      set.buffer = parse_fifo_impl(value, where);
    } else if (key == "reg") {
      set.reg = parse_fifo_impl(value, where);
    } else if (key == "reg_depth") {
      int d = 0;
      try {
        size_t used = 0;
        d = std::stoi(value, &used);
        if (used != value.size()) d = 0;
      } catch (const std::exception&) {
        d = 0;
      }
      if (d < 1) throw LoadError(where + ": reg_depth must be an integer >= 1, got '" + value + "'");
      set.reg_depth = d;
    } else if (key == "fork") {
      set.fork = parse_fork_impl(value, where);
    } else if (key == "fu") {
      set.fu = parse_fu_impl(value, where);
    } else if (key == "lat") {
      int latency = 0;
      if (!(iss >> latency) || latency < 1) throw LoadError(where + ": expected 'lat <mnemonic> <latency >= 1>'");
      if (!find_op(value)) throw LoadError(where + ": unrecognized op mnemonic '" + value + "'");
      set.fu_latency[value] = latency;
    } else {
      throw LoadError(where + ": unknown key '" + key + "' (base, buffer, reg, reg_depth, fork, fu, lat)");
    }
    std::string trailing;
    if (iss >> trailing) throw LoadError(where + ": unexpected extra token '" + trailing + "'");
    seen_entry = true;
  }
  return set;
}
