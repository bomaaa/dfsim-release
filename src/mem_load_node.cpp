#include "mem_load_node.h"

#include "memory_region.h"
#include "stats.h"

MemLoadNode::MemLoadNode(std::string name, AddressGenerator ag, MemoryRegion* region,
                          uint32_t max_outstanding, IMemoryTimingModel* timing_model,
                          RateConfig rate)
    : Node(std::move(name)),
      ag_(ag),
      region_(region),
      max_outstanding_(max_outstanding),
      timing_model_(timing_model),
      gate_(rate) {
  outputs_.resize(1);
}

void MemLoadNode::propagate_valid() {
  outputs_[0].valid = fifo_.valid_out() && gate_.active();
  if (outputs_[0].valid) outputs_[0].data = fifo_.front();
}

void MemLoadNode::commit(uint64_t cycle) {
  // Idempotent per cycle even if this model is shared by other nodes
  // (one MemoryRegion's shared_timing(), referenced by several tiles) --
  // see timing_model.h.
  timing_model_->tick(cycle);

  // Decide whether to issue a new request BEFORE mutating any state below
  // -- "outstanding" must reflect the count entering this cycle (matches
  // the real AG tile: stall_outstanding gates rd/ar_valid off n_outstanding
  // as of the start of the cycle, not a value already updated by this same
  // cycle's delivery).
  bool issue_now = would_issue_this_cycle();

  bool fired_out = outputs_[0].valid && outputs_[0].ready;
  bool room_for_delivery = fifo_.ready_in(outputs_[0].ready);  // same test SourceNode uses
  bool deliver = !pending_.empty() && pending_.front().completed && room_for_delivery;
  uint32_t data_in = 0;
  if (deliver) {
    // The functional read happens at COMPLETION time, not issue time --
    // the memory contents a delayed request observes are whatever is
    // actually there once its latency has elapsed, not frozen at issue.
    data_in = region_->read32(pending_.front().addr);
    pending_.pop_front();
  }
  fifo_.commit(deliver, fired_out, data_in);

  last_issue_rejected_ = false;
  if (issue_now) {
    uint32_t addr = ag_.current_addr();
    pending_.push_back({addr, false});
    PendingRead* slot = &pending_.back();
    bool accepted = timing_model_->try_issue_read(addr, [slot] { slot->completed = true; });
    if (accepted) {
      ag_.advance();
    } else {
      // Never actually issued -- safe to roll back: try_issue_read's
      // never-synchronous-fire contract (timing_model.h) guarantees
      // on_complete cannot have already run by the time try_issue_read
      // itself returns.
      pending_.pop_back();
      last_issue_rejected_ = true;
    }
  }
}

void MemLoadNode::collect_stats(StatsRecorder& rec) const {
  if (exhausted()) {
    rec.tally("exhausted");
  } else if (!fifo_.valid_out()) {
    rec.tally("idle");
  } else if (!outputs_[0].ready) {
    rec.tally("blocked_backpressure");
  } else {
    rec.tally("flowing");
  }
  if (would_issue_this_cycle()) {
    rec.tally("mem_issued");
  } else if (!ag_.done()) {
    // Still has addresses left to generate, but the outstanding-request
    // counter is currently at its configured limit -- a real, observable
    // stall distinct from ordinary downstream backpressure.
    rec.tally("outstanding_stall");
  }
  if (last_issue_rejected_) rec.tally("backend_stall");
  rec.sample("outstanding_occupancy",
             static_cast<double>(pending_.size() + (fifo_.valid_out() ? 1 : 0)));
  if (!ag_.done()) rec.sample("last_addr_issued", static_cast<double>(ag_.current_addr()));
}
