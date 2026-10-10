#include "fork_node.h"

#include "stats.h"

ForkNode::ForkNode(std::string name, int fanout) : Node(std::move(name)) {
  outputs_.resize(fanout);
  sent_.assign(fanout, false);
}

void ForkNode::propagate_valid() {
  bool v = in_->valid;
  uint32_t d = in_->data;
  for (size_t i = 0; i < outputs_.size(); ++i) {
    outputs_[i].valid = v && !sent_[i];
    if (outputs_[i].valid) outputs_[i].data = d;
  }
}

bool ForkNode::propagate_ready() {
  bool all_ready = true;
  for (size_t i = 0; i < outputs_.size(); ++i) {
    all_ready = all_ready && (sent_[i] || outputs_[i].ready);
  }
  bool old = in_->ready;
  in_->ready = all_ready;
  return old != all_ready;
}

void ForkNode::commit(uint64_t /*cycle*/) {
  bool fired_in = in_->valid && in_->ready;  // upstream advances to a new token next cycle
  for (size_t i = 0; i < outputs_.size(); ++i) {
    bool fired_i = outputs_[i].valid && outputs_[i].ready;
    if (fired_in) {
      sent_[i] = false;  // fresh token incoming; nobody has sent it yet
    } else if (fired_i) {
      sent_[i] = true;
    }
  }
}

void ForkNode::collect_stats(StatsRecorder& rec) const {
  if (!in_->valid) {
    rec.tally("idle");
    return;
  }
  bool all_ready = true;
  for (size_t i = 0; i < outputs_.size(); ++i) {
    all_ready = all_ready && (sent_[i] || outputs_[i].ready);
  }
  // Directly surfaces routing/placement fan-out imbalance: a fork stuck
  // waiting on a slow branch, cycle after cycle, points at whichever
  // downstream path is under-provisioned relative to its siblings.
  rec.tally(all_ready ? "firing" : "waiting_on_sibling");
}
