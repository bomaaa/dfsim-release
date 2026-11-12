#include "mem_store_node.h"

#include <cstring>

#include "memory_region.h"
#include "stats.h"

MemStoreNode::MemStoreNode(std::string name, AddressGenerator ag, MemoryRegion* region,
                            IMemoryTimingModel* timing_model, RateConfig rate, bool accumulate)
    : Node(std::move(name)),
      ag_(ag),
      region_(region),
      timing_model_(timing_model),
      gate_(rate),
      accumulate_(accumulate) {}

bool MemStoreNode::try_issue(uint32_t addr) {
  return accumulate_ ? timing_model_->try_issue_accumulate(addr) : timing_model_->try_issue_write(addr);
}

void MemStoreNode::apply(uint32_t addr, uint32_t data) {
  if (!accumulate_) {
    region_->write32(addr, data);
    return;
  }
  float old_f, add_f;
  const uint32_t old = region_->read32(addr);
  std::memcpy(&old_f, &old, 4);
  std::memcpy(&add_f, &data, 4);
  const float sum = old_f + add_f;
  uint32_t bits;
  std::memcpy(&bits, &sum, 4);
  region_->write32(addr, bits);
}

bool MemStoreNode::propagate_ready() {
  bool old = in_->ready;
  // Gated low whenever the pending-write register is occupied: only one
  // write can be in flight to the backend at a time, so a new token
  // can't be accepted until the pending one has actually drained.
  in_->ready = !pending_.has_value() && !ag_.done() && gate_.active();
  return old != in_->ready;
}

void MemStoreNode::commit(uint64_t cycle) {
  timing_model_->tick(cycle);
  last_issue_rejected_ = false;

  // Try to drain a previously-rejected write first. `ready` was already
  // false this whole cycle while pending_ held a value (decided in Phase
  // B, before this commit() call), so `fired_in` below is guaranteed
  // false this same cycle -- these two blocks never both need backend
  // room in the same commit() call.
  if (pending_.has_value()) {
    if (try_issue(pending_->addr)) {
      apply(pending_->addr, pending_->data);
      pending_.reset();
    } else {
      last_issue_rejected_ = true;
    }
  }

  bool fired_in = in_->valid && in_->ready;
  if (fired_in) {
    uint32_t addr = ag_.current_addr();
    uint32_t data = in_->data;
    ag_.advance();
    received_++;
    if (try_issue(addr)) {
      apply(addr, data);
    } else {
      pending_ = PendingWrite{addr, data};
      last_issue_rejected_ = true;
    }
  }
}

void MemStoreNode::collect_stats(StatsRecorder& rec) const {
  if (ag_.done() && !pending_.has_value()) {
    rec.tally("exhausted");
  } else if (!in_->valid && !pending_.has_value()) {
    rec.tally("idle");
  } else {
    rec.tally("flowing");
  }
  if (in_->valid && in_->ready) rec.tally("mem_write");
  if (last_issue_rejected_) rec.tally("backend_stall");
}
