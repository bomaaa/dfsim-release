#include "fork_node.h"

#include "stats.h"

ForkNode::ForkNode(std::string name, int fanout, ForkImpl impl) : Node(std::move(name)), impl_(impl) {
  outputs_.resize(fanout);
  sent_.assign(fanout, false);
}

bool ForkNode::all_branches_done() const {
  for (size_t i = 0; i < outputs_.size(); ++i) {
    if (!(sent_[i] || outputs_[i].ready)) return false;
  }
  return true;
}

void ForkNode::propagate_valid() {
  bool v = impl_ == ForkImpl::Registered ? slot_valid_ : in_->valid;
  uint32_t d = impl_ == ForkImpl::Registered ? slot_data_ : in_->data;
  for (size_t i = 0; i < outputs_.size(); ++i) {
    outputs_[i].valid = v && !sent_[i];
    if (outputs_[i].valid) outputs_[i].data = d;
  }
}

bool ForkNode::propagate_ready() {
  bool r = all_branches_done();
  if (impl_ == ForkImpl::Registered) r = !slot_valid_ || r;
  bool old = in_->ready;
  in_->ready = r;
  return old != r;
}

void ForkNode::commit(uint64_t /*cycle*/) {
  bool fired_in = in_->valid && in_->ready;
  if (impl_ == ForkImpl::Combinational) {
    for (size_t i = 0; i < outputs_.size(); ++i) {
      bool fired_i = outputs_[i].valid && outputs_[i].ready;
      if (fired_in) {
        sent_[i] = false;  // upstream advances to a new token next cycle; nobody has sent it yet
      } else if (fired_i) {
        sent_[i] = true;
      }
    }
    return;
  }
  // Registered: the held token leaves once every branch has taken it.
  if (slot_valid_ && all_branches_done()) slot_valid_ = false;
  if (slot_valid_) {
    for (size_t i = 0; i < outputs_.size(); ++i) {
      if (outputs_[i].valid && outputs_[i].ready) sent_[i] = true;
    }
  }
  if (fired_in) {  // only possible with the slot empty or emptying this cycle
    slot_valid_ = true;
    slot_data_ = in_->data;
    sent_.assign(outputs_.size(), false);
  }
}

void ForkNode::collect_stats(StatsRecorder& rec) const {
  bool holding = impl_ == ForkImpl::Registered ? slot_valid_ : in_->valid;
  if (!holding) {
    rec.tally("idle");
    return;
  }
  // Directly surfaces routing/placement fan-out imbalance: a fork stuck
  // waiting on a slow branch, cycle after cycle, points at whichever
  // downstream path is under-provisioned relative to its siblings.
  rec.tally(all_branches_done() ? "firing" : "waiting_on_sibling");
}
