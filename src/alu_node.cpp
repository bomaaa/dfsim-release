#include "alu_node.h"

#include "stats.h"

AluNode::AluNode(std::string name, Op op, int arity, int latency, FuImpl impl)
    : Node(std::move(name)), op_(op), arity_(arity), impl_(impl), inputs_(arity, nullptr) {
  outputs_.resize(1);
  pipeline_.reserve(latency);
  for (int i = 0; i < latency; ++i) pipeline_.emplace_back(1);
}

bool AluNode::advance() const {
  bool ready_out = outputs_[0].ready;
  if (impl_ == FuImpl::StallAllBubble) return ready_out || !pipeline_.back().valid_out();
  return ready_out;
}

// stage_ready[i]: stage i can take a token this cycle. For the stall-all
// models every stage shares the one enable.
std::vector<bool> AluNode::stage_ready_chain() const {
  int L = static_cast<int>(pipeline_.size());
  std::vector<bool> stage_ready(L);
  if (impl_ != FuImpl::PerStageElastic) {
    stage_ready.assign(L, advance());
    return stage_ready;
  }
  bool next_ready = outputs_[0].ready;
  for (int i = L - 1; i >= 0; --i) {
    stage_ready[i] = pipeline_[i].ready_in(next_ready);
    next_ready = stage_ready[i];
  }
  return stage_ready;
}

void AluNode::propagate_valid() {
  const auto& tail = pipeline_.back();
  outputs_[0].valid = tail.valid_out();
  if (outputs_[0].valid) outputs_[0].data = tail.front();
}

bool AluNode::propagate_ready() {
  std::vector<bool> stage_ready = stage_ready_chain();
  bool stage0_ready = stage_ready[0];
  bool changed = false;
  // Join semantics (§2.4), generalized to N operands: port i is only
  // "ready" if every *other* operand is also present this cycle, so all N
  // fire together. For arity 1 the inner loop is empty and this collapses
  // to r == stage0_ready, matching the plain unary case exactly.
  for (int i = 0; i < arity_; ++i) {
    bool others_valid = true;
    for (int j = 0; j < arity_; ++j) {
      if (j != i) others_valid = others_valid && inputs_[j]->valid;
    }
    bool r = stage0_ready && others_valid;
    if (inputs_[i]->ready != r) changed = true;
    inputs_[i]->ready = r;
  }
  return changed;
}

void AluNode::commit(uint64_t cycle) {
  int L = static_cast<int>(pipeline_.size());
  std::vector<bool> stage_ready = stage_ready_chain();

  bool all_valid = true;
  for (int i = 0; i < arity_; ++i) all_valid = all_valid && inputs_[i]->valid;
  bool join_fire = all_valid && stage_ready[0];

  uint32_t result = 0;
  if (join_fire) {
    uint32_t a = inputs_[0]->data;
    uint32_t b = (arity_ >= 2) ? inputs_[1]->data : 0;
    uint32_t c = (arity_ >= 3) ? inputs_[2]->data : 0;
    result = compute_op(op_, a, b, c, name_, cycle);
  }

  // Compute every stage's fired_in/fired_out/data_in from pre-commit state
  // first, then commit them all together (§5 Phase C: never let one stage's
  // new state leak into another stage's computation this same cycle).
  std::vector<bool> fin(L), fout(L);
  std::vector<uint32_t> din(L, 0);
  if (impl_ != FuImpl::PerStageElastic) {
    // One enable: every occupied stage shifts on, stage 0 takes the join's
    // result (or a bubble). On the last stage the token leaves only if
    // downstream takes it -- guaranteed whenever it shifts, since advance
    // implies ready_out or an empty last stage.
    bool adv = stage_ready[0];
    for (int i = 0; i < L; ++i) {
      fin[i] = (i == 0) ? join_fire : (adv && pipeline_[i - 1].valid_out());
      din[i] = (i == 0) ? result : pipeline_[i - 1].front();
      fout[i] = adv && pipeline_[i].valid_out();
    }
    for (int i = 0; i < L; ++i) pipeline_[i].commit(fin[i], fout[i], din[i]);
    return;
  }
  for (int i = 0; i < L; ++i) {
    fin[i] = (i == 0) ? join_fire : (pipeline_[i - 1].valid_out() && stage_ready[i]);
    din[i] = (i == 0) ? result : pipeline_[i - 1].front();
    fout[i] = (i + 1 < L) ? (pipeline_[i].valid_out() && stage_ready[i + 1])
                           : (pipeline_[i].valid_out() && outputs_[0].ready);
  }
  for (int i = 0; i < L; ++i) pipeline_[i].commit(fin[i], fout[i], din[i]);
}

bool AluNode::has_token() const {
  for (const auto& s : pipeline_) {
    if (s.valid_out()) return true;
  }
  return false;
}

void AluNode::collect_stats(StatsRecorder& rec) const {
  int valid_count = 0;
  for (int i = 0; i < arity_; ++i) {
    if (inputs_[i]->valid) valid_count++;
  }
  if (valid_count == 0) {
    rec.tally("starved_all");
  } else if (valid_count < arity_) {
    rec.tally("starved_partial");
    // Which specific port(s) are the reason the join can't fire yet --
    // the per-run, *observed* half of the static/dynamic imbalance
    // comparison in src/reconvergence.cpp (see README's "Reconvergent-path
    // imbalance"). A port can show up here even with no reconvergent fork
    // upstream at all (e.g. simply the slower of two independent input
    // streams) -- this tally doesn't assume or require one.
    static const char* const kStraggler[] = {"straggler_a", "straggler_b", "straggler_c"};
    for (int i = 0; i < arity_; ++i) {
      if (!inputs_[i]->valid) rec.tally(kStraggler[i]);
    }
  } else {
    // All operands present: either the join fires this cycle, or it's
    // being held back by internal/downstream backpressure.
    bool stage0_ready = stage_ready_chain()[0];
    rec.tally(stage0_ready ? "firing" : "backpressured");
  }
  // Distinct from "firing" (accepting *new* work): a slow multi-cycle op
  // (e.g. fsqrt) can have work in flight without accepting new operands
  // that same cycle.
  for (const auto& stage : pipeline_) {
    if (stage.valid_out()) {
      rec.tally("busy");
      break;
    }
  }
}

std::vector<std::pair<std::string, const Channel*>> AluNode::input_ports() const {
  // Matches this project's own port=a/b/c convention (graph.cpp) and the
  // real CGRA-ME netlist's in_a/in_b/in_c wire names (mapped_graph.cpp) --
  // arity_ is always 1, 2, or 3 (see alu_ops.h), so indexing is safe.
  static const char* const kLabels[] = {"in_a", "in_b", "in_c"};
  std::vector<std::pair<std::string, const Channel*>> result;
  for (int i = 0; i < arity_; ++i) result.push_back({kLabels[i], inputs_[i]});
  return result;
}
