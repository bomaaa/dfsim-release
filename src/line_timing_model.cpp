#include "line_timing_model.h"

#include <algorithm>
#include <sstream>
#include <utility>

LineTimingModel::LineTimingModel(std::unique_ptr<IMemoryTimingModel> backend, LineTimingConfig cfg)
    : backend_(std::move(backend)), cfg_(cfg) {
  const uint32_t words = cfg_.line_bytes / 4;
  full_mask_ = words >= 64 ? ~uint64_t{0} : (uint64_t{1} << words) - 1;
}

void LineTimingModel::tick(uint64_t dfsim_cycle) {
  if (have_ticked_ && dfsim_cycle == cycle_) return;  // idempotent per cycle
  have_ticked_ = true;
  cycle_ = dfsim_cycle;
  backend_->tick(dfsim_cycle);
  while (!hits_.empty() && hits_.front().first <= cycle_) {
    auto callback = std::move(hits_.front().second);
    hits_.pop_front();
    callback();
  }
  std::vector<uint32_t> idle;
  for (const uint32_t line : write_order_)
    if (cycle_ - write_lines_.at(line).last_write >= cfg_.write_idle) idle.push_back(line);
  for (const uint32_t line : idle) close_write(line);
  while (!write_queue_.empty() && backend_->try_issue_write(write_queue_.front())) {
    write_queue_.pop_front();
    counters_.line_writes++;
  }
  while (!prefetch_queue_.empty() && misses_.size() < cfg_.miss_lines) {
    const uint32_t line = prefetch_queue_.front();
    if (!buffered(line) && !misses_.count(line)) {
      if (!issue_line(line)) break;  // backend full; retry next cycle
      counters_.prefetches++;
    }
    prefetch_queue_.pop_front();
    prefetch_queued_.erase(line);
  }
}

void LineTimingModel::touch_buffer(uint32_t line) {
  auto it = buffer_index_.find(line);
  if (it != buffer_index_.end()) {
    buffer_.splice(buffer_.begin(), buffer_, it->second);
    return;
  }
  if (!cfg_.buffer_lines) return;
  buffer_.push_front(line);
  buffer_index_[line] = buffer_.begin();
  if (buffer_.size() > cfg_.buffer_lines) {
    buffer_index_.erase(buffer_.back());
    buffer_.pop_back();
  }
}

bool LineTimingModel::issue_line(uint32_t line) {
  // The completion runs inside a later backend tick(), as every backend
  // completion does; the line's waiting reads complete with it.
  const bool accepted = backend_->try_issue_read(line, [this, line] {
    auto node = misses_.extract(line);
    touch_buffer(line);
    for (auto& callback : node.mapped().waiting) callback();
  });
  if (accepted) {
    misses_[line];
    counters_.line_reads++;
  }
  return accepted;
}

void LineTimingModel::queue_prefetch(uint32_t line) {
  for (uint32_t i = 1; i <= cfg_.prefetch; ++i) {
    const uint32_t next = line + i * cfg_.line_bytes;
    if (next < line) break;  // address space wrap
    if (buffered(next) || misses_.count(next) || prefetch_queued_.count(next)) continue;
    prefetch_queue_.push_back(next);
    prefetch_queued_.insert(next);
  }
}

bool LineTimingModel::try_issue_read(uint32_t addr, std::function<void()> on_complete) {
  const uint32_t line = line_of(addr);
  if (buffered(line)) {
    touch_buffer(line);
    hits_.emplace_back(cycle_ + 1, std::move(on_complete));
    counters_.reads++;
    counters_.buffer_hits++;
    queue_prefetch(line);
    return true;
  }
  auto miss = misses_.find(line);
  if (miss != misses_.end()) {
    miss->second.waiting.push_back(std::move(on_complete));
    counters_.reads++;
    counters_.merged++;
    queue_prefetch(line);
    return true;
  }
  if (misses_.size() >= cfg_.miss_lines || !issue_line(line)) return false;
  misses_.at(line).waiting.push_back(std::move(on_complete));
  counters_.reads++;
  queue_prefetch(line);
  return true;
}

void LineTimingModel::close_write(uint32_t line) {
  write_lines_.erase(line);
  write_order_.erase(std::find(write_order_.begin(), write_order_.end(), line));
  write_queue_.push_back(line);
}

bool LineTimingModel::try_issue_write(uint32_t addr) {
  const uint32_t line = line_of(addr);
  const uint64_t bit = uint64_t{1} << ((addr - line) / 4);
  auto open = write_lines_.find(line);
  if (open == write_lines_.end()) {
    if (write_queue_.size() >= cfg_.write_lines) return false;
    if (write_order_.size() >= cfg_.write_lines) close_write(write_order_.front());
    open = write_lines_.emplace(line, WriteLine{}).first;
    write_order_.push_back(line);
  }
  open->second.mask |= bit;
  open->second.last_write = cycle_;
  counters_.writes++;
  if (open->second.mask == full_mask_) close_write(line);
  return true;
}

bool LineTimingModel::try_issue_accumulate(uint32_t addr) {
  // A refused write after an accepted read is harmless: the retry's read
  // merges with the line already in flight or buffered.
  if (!try_issue_read(addr, [] {})) return false;
  counters_.accumulates++;
  return try_issue_write(addr);
}

void LineTimingModel::describe(std::ostream& out) const {
  out << "line coalescing (" << cfg_.line_bytes << " B): " << counters_.reads << " reads -> "
      << counters_.line_reads << " line reads (" << counters_.merged << " merged in flight, "
      << counters_.buffer_hits << " buffer hits, " << counters_.prefetches << " prefetches); "
      << counters_.writes << " writes -> " << counters_.line_writes << " line writes";
  if (counters_.accumulates) out << " (" << counters_.accumulates << " accumulating)";
  std::ostringstream inner;
  backend_->describe(inner);
  if (!inner.str().empty()) out << "; " << inner.str();
}
