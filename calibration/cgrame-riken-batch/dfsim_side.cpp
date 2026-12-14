// dfsim side of the CGRA-ME RIKEN_Batch primitive calibration: the scenarios of
// ../scenarios.h through dfsim's primitives as the `cgrame-riken-batch` preset
// configures them. Must equal golden_rtl.txt exactly with the built-in
// cgrame-riken-batch preset (the RTL-calibrated set; see README.md). argv[1]: the preset (name or file).
#include "../../src/alu_node.h"
#include "../../src/buffer_node.h"
#include "../../src/fork_node.h"
#include "../../src/primitives.h"
#include "../scenarios.h"

using namespace calib;

namespace {

Trace run(Node& node, std::vector<Channel>& in, const Scenario& s) {
  Trace t;
  size_t next = 0;
  auto& outs = node.outputs_mut();
  for (int c = 0; c < s.cycles; ++c) {
    bool have = next < s.tokens.size() && s.tokens[next].avail <= c;
    for (auto& ch : in) {
      ch.valid = have;
      ch.data = have ? s.tokens[next].data : 0;
    }
    node.propagate_valid();
    for (size_t o = 0; o < outs.size(); ++o) outs[o].ready = s.ready(static_cast<int>(o), c, s.seed);
    for (int k = 0; k < 4 && node.propagate_ready(); ++k) {
    }
    bool fired = have;
    for (auto& ch : in) fired = fired && ch.ready;
    if (fired) {
      t.in.push_back(c);
      next++;
    }
    for (size_t o = 0; o < outs.size(); ++o) {
      if (outs[o].valid && outs[o].ready) {
        t.out[o].push_back(c);
        t.data[o].push_back(outs[o].data);
      }
    }
    node.commit(static_cast<uint64_t>(c));
  }
  return t;
}

}  // namespace

int main(int argc, char** argv) {
  const PrimitiveSet p = load_primitive_set(argc > 1 ? argv[1] : "cgrame-riken-batch");
  struct Buf {
    const char* name;
    int depth;
    FifoImpl impl;
  } bufs[] = {
      {"buf2", 2, p.buffer},            // cgrame_elastic_buffer_enable_32b_depth_2 (fwft_fifo)
      {"reg", p.reg_depth, p.reg},      // cgrame_elastic_register_32b (IO register, data + skid register)
  };
  for (const auto& b : bufs) {
    for (const auto& s : scenarios()) {
      BufferNode n("n", b.depth, std::nullopt, b.impl);
      std::vector<Channel> in(1);
      n.set_input(&in[0]);
      print(b.name, s, run(n, in, s), 1);
    }
  }
  for (const auto& s : scenarios()) {
    ForkNode n("n", 2, p.fork);
    std::vector<Channel> in(1);
    n.set_input(&in[0]);
    print("fork3", s, run(n, in, s), 2);  // RTL: 1-to-3 fork, third branch always ready
  }
  struct Fu {
    const char* name;
    const char* op;
  } fus[] = {{"fu_add", "fadd"}, {"fu_exp", "fexp"}, {"fu_log", "flog"},
             {"fu_div", "fdiv"},  {"fu_sqrt", "fsqrt"}, {"fu_cmp", "cmp"}};
  for (const auto& fu : fus) {
    for (const auto& s : scenarios()) {
      const OpInfo* op = find_op(fu.op);
      AluNode n("n", op->op, op->arity, p.latency_of(fu.op, op->default_latency), p.fu);
      std::vector<Channel> in(op->arity);
      for (int i = 0; i < op->arity; ++i) n.set_input(i, &in[i]);
      print(fu.name, s, run(n, in, s), 1, /*with_data=*/false);
    }
  }
  return 0;
}
