#include "spm_timing_model.h"

#include <utility>

void SpmTimingModel::tick(uint64_t dfsim_cycle) {
  if (have_ticked_ && dfsim_cycle == cycle_) return;  // idempotent per cycle
  have_ticked_ = true;
  cycle_ = dfsim_cycle;
  while (!pending_.empty() && pending_.front().first <= cycle_) {
    auto callback = std::move(pending_.front().second);
    pending_.pop_front();
    callback();
  }
}

bool SpmTimingModel::claim(uint32_t addr) {
  uint64_t& stamp = bank_stamp_[(addr / 4) % cfg_.banks];
  if (stamp == cycle_ + 1) {
    counters_.conflicts++;
    return false;
  }
  stamp = cycle_ + 1;
  return true;
}

bool SpmTimingModel::try_issue_read(uint32_t addr, std::function<void()> on_complete) {
  if (!claim(addr)) return false;
  // Constant latency, so completions stay in issue order.
  pending_.emplace_back(cycle_ + cfg_.latency, std::move(on_complete));
  counters_.reads++;
  return true;
}

bool SpmTimingModel::try_issue_write(uint32_t addr) {
  if (!claim(addr)) return false;
  counters_.writes++;
  return true;
}

void SpmTimingModel::describe(std::ostream& out) const {
  out << "scratchpad (" << cfg_.banks << " banks, " << cfg_.latency << "-cycle): " << counters_.reads
      << " reads, " << counters_.writes << " writes, " << counters_.conflicts << " bank conflicts";
}
