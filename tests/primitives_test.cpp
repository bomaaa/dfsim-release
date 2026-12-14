// Cycle-exact unit test of the selectable primitive implementations
// (src/primitives.h): each node is driven directly with a scripted
// producer (tokens available from a given cycle) and a scripted
// downstream ready pattern, and the exact cycles at which tokens enter and
// leave are checked. Also checks preset lookup and preset-file parsing.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "../src/alu_node.h"
#include "../src/buffer_node.h"
#include "../src/errors.h"
#include "../src/fork_node.h"
#include "../src/primitives.h"

namespace {

int checks = 0;
void check(bool cond, const std::string& msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg.c_str());
    std::exit(1);
  }
}

std::string join(const std::vector<int>& v) {
  std::string s;
  for (int x : v) s += (s.empty() ? "" : ",") + std::to_string(x);
  return s;
}

void check_cycles(const std::vector<int>& got, const std::vector<int>& want, const std::string& what) {
  check(got == want, what + ": got [" + join(got) + "], want [" + join(want) + "]");
}

struct Token {
  int avail;  // first cycle the producer presents it
  uint32_t data;
};

// Producer feeding every input port the same way (one script per port).
struct Producer {
  std::vector<Token> tokens;
  size_t next = 0;
};

struct Trace {
  std::vector<std::vector<int>> in_fire;   // per input port: cycles a token entered
  std::vector<std::vector<int>> out_fire;  // per output: cycles a token left
  std::vector<std::vector<uint32_t>> out_data;
};

// Runs `node` for `cycles` cycles. ready(o, cycle) is output o's downstream ready.
Trace run(Node& node, std::vector<Channel>& in, std::vector<Producer> prod,
          const std::function<bool(size_t, int)>& ready, int cycles) {
  Trace t;
  t.in_fire.resize(in.size());
  t.out_fire.resize(node.outputs_view().size());
  t.out_data.resize(node.outputs_view().size());
  for (int c = 0; c < cycles; ++c) {
    for (size_t p = 0; p < in.size(); ++p) {
      auto& pr = prod[p];
      in[p].valid = pr.next < pr.tokens.size() && pr.tokens[pr.next].avail <= c;
      if (in[p].valid) in[p].data = pr.tokens[pr.next].data;
    }
    node.propagate_valid();
    auto& outs = node.outputs_mut();
    for (size_t o = 0; o < outs.size(); ++o) outs[o].ready = ready(o, c);
    for (int k = 0; k < 4 && node.propagate_ready(); ++k) {
    }
    for (size_t p = 0; p < in.size(); ++p) {
      if (in[p].valid && in[p].ready) {
        t.in_fire[p].push_back(c);
        prod[p].next++;
      }
    }
    for (size_t o = 0; o < outs.size(); ++o) {
      if (outs[o].valid && outs[o].ready) {
        t.out_fire[o].push_back(c);
        t.out_data[o].push_back(outs[o].data);
      }
    }
    node.commit(static_cast<uint64_t>(c));
  }
  return t;
}

std::vector<Token> stream(int n, int from = 0) {
  std::vector<Token> v;
  for (int i = 0; i < n; ++i) v.push_back({from, static_cast<uint32_t>(i + 1)});
  return v;
}

auto always = [](size_t, int) { return true; };

void test_buffer_rules() {
  // Always-valid producer, always-ready consumer, 6 tokens.
  struct Case {
    FifoImpl impl;
    int depth;
    std::vector<int> in, out;
  } cases[] = {
      // original rule: a full FIFO accepts while it dequeues -> full rate even at depth 1
      {FifoImpl::AcceptOnDequeue, 1, {0, 1, 2, 3, 4, 5}, {1, 2, 3, 4, 5, 6}},
      // stop when full: depth 1 runs at half rate (fwft_fifo / Chisel Queue)
      {FifoImpl::StopWhenFull, 1, {0, 2, 4, 6, 8, 10}, {1, 3, 5, 7, 9, 11}},
      // ... depth 2 restores full rate (skid buffer)
      {FifoImpl::StopWhenFull, 2, {0, 1, 2, 3, 4, 5}, {1, 2, 3, 4, 5, 6}},
      // stop passes straight through: full rate with a ready consumer
      {FifoImpl::FollowDownstream, 1, {0, 1, 2, 3, 4, 5}, {1, 2, 3, 4, 5, 6}},
  };
  for (auto& cs : cases) {
    BufferNode b("b", cs.depth, std::nullopt, cs.impl);
    std::vector<Channel> in(1);
    b.set_input(&in[0]);
    Trace t = run(b, in, {Producer{stream(6)}}, always, 14);
    std::string what = std::string("buffer ") + to_string(cs.impl) + " depth " + std::to_string(cs.depth);
    check_cycles(t.in_fire[0], cs.in, what + " in");
    check_cycles(t.out_fire[0], cs.out, what + " out");
  }
  // Consumer stalled on cycles 2..4: an empty follow_downstream register
  // refuses input while stopped; stop_when_full still fills its free slot.
  auto stall = [](size_t, int c) { return c < 2 || c > 4; };
  {
    BufferNode b("b", 1, std::nullopt, FifoImpl::FollowDownstream);
    std::vector<Channel> in(1);
    b.set_input(&in[0]);
    Trace t = run(b, in, {Producer{{{3, 1}, {3, 2}}}}, stall, 10);
    check_cycles(t.in_fire[0], {5, 6}, "follow_downstream empty+stopped in");
    check_cycles(t.out_fire[0], {6, 7}, "follow_downstream empty+stopped out");
  }
  {
    BufferNode b("b", 1, std::nullopt, FifoImpl::StopWhenFull);
    std::vector<Channel> in(1);
    b.set_input(&in[0]);
    Trace t = run(b, in, {Producer{{{3, 1}, {3, 2}}}}, stall, 10);
    check_cycles(t.in_fire[0], {3, 6}, "stop_when_full empty+stopped in");
    check_cycles(t.out_fire[0], {5, 7}, "stop_when_full empty+stopped out");
  }
}

void test_fork() {
  // Combinational: 0-cycle latency, full rate.
  {
    ForkNode f("f", 2, ForkImpl::Combinational);
    std::vector<Channel> in(1);
    f.set_input(&in[0]);
    Trace t = run(f, in, {Producer{stream(4)}}, always, 8);
    check_cycles(t.in_fire[0], {0, 1, 2, 3}, "comb fork in");
    check_cycles(t.out_fire[0], {0, 1, 2, 3}, "comb fork out0");
    check_cycles(t.out_fire[1], {0, 1, 2, 3}, "comb fork out1");
  }
  // Registered: 1-cycle latency, and still full rate because the slot
  // refills in the cycle it empties.
  {
    ForkNode f("f", 2, ForkImpl::Registered);
    std::vector<Channel> in(1);
    f.set_input(&in[0]);
    Trace t = run(f, in, {Producer{stream(4)}}, always, 8);
    check_cycles(t.in_fire[0], {0, 1, 2, 3}, "reg fork in");
    check_cycles(t.out_fire[0], {1, 2, 3, 4}, "reg fork out0");
    check_cycles(t.out_fire[1], {1, 2, 3, 4}, "reg fork out1");
    check(t.out_data[1] == std::vector<uint32_t>({1, 2, 3, 4}), "reg fork data in order");
    check(!f.is_fork() && f.is_stateful(), "reg fork is stateful, not a Phase-A fork");
  }
  // Registered, branch 1 ready only on even cycles: branch 0 takes each
  // token at once (eager), the slot frees when branch 1 has taken it and
  // refills that same cycle.
  {
    ForkNode f("f", 2, ForkImpl::Registered);
    std::vector<Channel> in(1);
    f.set_input(&in[0]);
    auto r = [](size_t o, int c) { return o == 0 || c % 2 == 0; };
    Trace t = run(f, in, {Producer{stream(3)}}, r, 10);
    check_cycles(t.in_fire[0], {0, 2, 4}, "reg fork uneven in");
    check_cycles(t.out_fire[0], {1, 3, 5}, "reg fork uneven out0");
    check_cycles(t.out_fire[1], {2, 4, 6}, "reg fork uneven out1");
  }
}

void test_fu() {
  // Unary op, latency 3. Tokens available at cycles 0 and 2 (a bubble
  // between them); downstream stopped on cycles 3..5.
  auto r = [](size_t, int c) { return c < 3 || c > 5; };
  std::vector<Token> toks = {{0, 1}, {2, 2}};
  {
    // Per-stage elastic stages: the bubble collapses while stalled, so
    // the two results leave back to back.
    AluNode a("a", Op::Not, 1, 3, FuImpl::PerStageElastic);
    std::vector<Channel> in(1);
    a.set_input(0, &in[0]);
    Trace t = run(a, in, {Producer{toks}}, r, 12);
    check_cycles(t.in_fire[0], {0, 2}, "per_stage in");
    check_cycles(t.out_fire[0], {6, 7}, "per_stage out");
  }
  {
    // One enable: the whole pipeline freezes, the bubble survives.
    AluNode a("a", Op::Not, 1, 3, FuImpl::StallAll);
    std::vector<Channel> in(1);
    a.set_input(0, &in[0]);
    Trace t = run(a, in, {Producer{toks}}, r, 12);
    check_cycles(t.in_fire[0], {0, 2}, "stall_all in");
    check_cycles(t.out_fire[0], {6, 8}, "stall_all out");
    check(t.out_data[0] == std::vector<uint32_t>({~1u, ~2u}), "stall_all data");
  }
  // Pipeline empty, downstream stopped on cycles 0..2: stall_all refuses
  // input (stop passes straight through), stall_all_bubble fills.
  auto r2 = [](size_t, int c) { return c > 2; };
  {
    AluNode a("a", Op::Not, 1, 3, FuImpl::StallAll);
    std::vector<Channel> in(1);
    a.set_input(0, &in[0]);
    Trace t = run(a, in, {Producer{stream(1)}}, r2, 10);
    check_cycles(t.in_fire[0], {3}, "stall_all empty+stopped in");
    check_cycles(t.out_fire[0], {6}, "stall_all empty+stopped out");
  }
  {
    AluNode a("a", Op::Not, 1, 3, FuImpl::StallAllBubble);
    std::vector<Channel> in(1);
    a.set_input(0, &in[0]);
    Trace t = run(a, in, {Producer{stream(1)}}, r2, 10);
    check_cycles(t.in_fire[0], {0}, "stall_all_bubble empty+stopped in");
    check_cycles(t.out_fire[0], {3}, "stall_all_bubble empty+stopped out");
  }
  // Streaming, always ready: every model runs at full rate with latency 3.
  for (FuImpl impl : {FuImpl::PerStageElastic, FuImpl::StallAll, FuImpl::StallAllBubble}) {
    AluNode a("a", Op::Not, 1, 3, impl);
    std::vector<Channel> in(1);
    a.set_input(0, &in[0]);
    Trace t = run(a, in, {Producer{stream(4)}}, always, 10);
    check_cycles(t.out_fire[0], {3, 4, 5, 6}, std::string(to_string(impl)) + " streaming out");
  }
  // Binary join under stall_all: operand b arrives 2 cycles late.
  {
    AluNode a("a", Op::Add, 2, 2, FuImpl::StallAll);
    std::vector<Channel> in(2);
    a.set_input(0, &in[0]);
    a.set_input(1, &in[1]);
    Trace t = run(a, in, {Producer{stream(2)}, Producer{stream(2, 2)}}, always, 8);
    check_cycles(t.in_fire[0], {2, 3}, "stall_all join a");
    check_cycles(t.in_fire[1], {2, 3}, "stall_all join b");
    check_cycles(t.out_fire[0], {4, 5}, "stall_all join out");
  }
}

void test_presets() {
  PrimitiveSet d = load_primitive_set("dfsim");
  check(d.buffer == FifoImpl::AcceptOnDequeue && d.reg == FifoImpl::AcceptOnDequeue &&
            d.fork == ForkImpl::Combinational && d.fu == FuImpl::PerStageElastic && d.fu_latency.empty(),
        "dfsim preset is the original behavior");
  PrimitiveSet rb = load_primitive_set("cgrame-riken-batch");
  check(rb.buffer == FifoImpl::StopWhenFull && rb.reg == FifoImpl::StopWhenFull && rb.reg_depth == 2 &&
            rb.fork == ForkImpl::Combinational && rb.fu == FuImpl::StallAll && rb.fu_latency.empty(),
        "cgrame-riken-batch preset (RTL-calibrated)");
  PrimitiveSet c = load_primitive_set("chigra");
  check(c.fork == ForkImpl::Registered && c.buffer == FifoImpl::StopWhenFull &&
            c.reg == FifoImpl::AcceptOnDequeue && c.fu == FuImpl::StallAllBubble,
        "chigra preset");
  PrimitiveSet v = load_primitive_set("cgrame-vanilla");
  check(v.reg == FifoImpl::FollowDownstream && v.latency_of("fadd", 4) == 3 && v.latency_of("ffma", 4) == 4,
        "cgrame-vanilla preset");

  const char* path = "tmp/primitives_test_preset.txt";
  {
    std::ofstream f(path);
    f << "# test\nbase chigra\nbuffer accept_on_dequeue  # override one role\nlat fadd 7\n";
  }
  PrimitiveSet p = load_primitive_set(path);
  check(p.fork == ForkImpl::Registered && p.buffer == FifoImpl::AcceptOnDequeue && p.latency_of("fadd", 4) == 7,
        "preset file: base + override + lat");

  auto rejects = [&](const std::string& body, const std::string& what) {
    {
      std::ofstream f(path);
      f << body;
    }
    bool threw = false;
    try {
      load_primitive_set(path);
    } catch (const LoadError&) {
      threw = true;
    }
    check(threw, "preset file rejects " + what);
  };
  rejects("fork sideways\n", "unknown value");
  rejects("colour blue\n", "unknown key");
  rejects("fork registered\nbase dfsim\n", "base after an entry");
  rejects("lat nosuchop 3\n", "unknown op");
  rejects("lat fadd 0\n", "latency 0");
  rejects("fu stall_all extra\n", "trailing token");
  rejects("reg_depth 0\n", "reg_depth 0");
  rejects("reg_depth 2x\n", "reg_depth not an integer");
  {
    std::ofstream f(path);
    f << "reg stop_when_full\nreg_depth 2\n";
  }
  PrimitiveSet rd = load_primitive_set(path);
  check(rd.reg == FifoImpl::StopWhenFull && rd.reg_depth == 2 && rd.buffer == FifoImpl::AcceptOnDequeue,
        "preset file: reg_depth");
  bool threw = false;
  try {
    load_primitive_set("no-such-preset-or-file");
  } catch (const LoadError&) {
    threw = true;
  }
  check(threw, "unknown preset name");
  std::remove(path);
}

}  // namespace

int main() {
  test_buffer_rules();
  test_fork();
  test_fu();
  test_presets();
  std::printf("primitives_test: %d checks passed\n", checks);
  return 0;
}
