#include "link_arbiter.h"

#include <algorithm>
#include <sstream>
#include <utility>

void LinkArbiter::tick(uint64_t dfsim_cycle) {
  if (have_ticked_ && dfsim_cycle == cycle_) return;  // idempotent per cycle
  have_ticked_ = true;
  cycle_ = dfsim_cycle;
  backend_->tick(dfsim_cycle);
  for (LinkPort* port : ports_) port->deliver(cycle_);
  if (ports_.empty()) return;
  for (size_t i = 0; i < ports_.size(); ++i) ports_[(next_port_ + i) % ports_.size()]->forward(cycle_);
  next_port_ = (next_port_ + 1) % ports_.size();
}

LinkPort::LinkPort(std::shared_ptr<LinkArbiter> arbiter, LinkConfig cfg, bool describe_backend)
    : arbiter_(std::move(arbiter)), cfg_(cfg), describe_backend_(describe_backend) {
  arbiter_->ports_.push_back(this);
}

LinkPort::~LinkPort() {
  auto& ports = arbiter_->ports_;
  ports.erase(std::find(ports.begin(), ports.end(), this));
  if (arbiter_->next_port_ >= ports.size()) arbiter_->next_port_ = 0;
}

void LinkPort::tick(uint64_t dfsim_cycle) { arbiter_->tick(dfsim_cycle); }

bool LinkPort::try_issue_read(uint32_t addr, std::function<void()> on_complete) {
  if (queue_.size() >= cfg_.queue) {
    counters_.refused++;
    return false;
  }
  queue_.push_back({arbiter_->cycle_ + cfg_.latency, addr, true, std::move(on_complete)});
  counters_.reads++;
  return true;
}

bool LinkPort::try_issue_write(uint32_t addr) {
  if (queue_.size() >= cfg_.queue) {
    counters_.refused++;
    return false;
  }
  queue_.push_back({arbiter_->cycle_ + cfg_.latency, addr, false, {}});
  counters_.writes++;
  return true;
}

void LinkPort::forward(uint64_t cycle) {
  IMemoryTimingModel& backend = *arbiter_->backend_;
  for (uint32_t sent = 0; !queue_.empty() && queue_.front().ready <= cycle && (!cfg_.rate || sent < cfg_.rate);
       ++sent) {
    Request& r = queue_.front();
    bool accepted;
    if (r.is_read) {
      // The completion travels back over the link: it is delivered
      // `latency` cycles after the backend completes the read.
      accepted = backend.try_issue_read(r.addr, [this, cb = r.on_complete] {
        responses_.emplace_back(arbiter_->cycle_ + cfg_.latency, cb);
      });
    } else {
      accepted = backend.try_issue_write(r.addr);
    }
    if (!accepted) break;  // head of line blocks this port only
    counters_.wait_cycles += cycle - r.ready;
    queue_.pop_front();
  }
}

void LinkPort::deliver(uint64_t cycle) {
  while (!responses_.empty() && responses_.front().first <= cycle) {
    auto callback = std::move(responses_.front().second);
    responses_.pop_front();
    callback();
  }
}

void LinkPort::describe(std::ostream& out) const {
  const uint64_t sent = counters_.reads + counters_.writes - queue_.size();
  out << "link (" << cfg_.latency << "-cycle, " << (cfg_.rate ? std::to_string(cfg_.rate) : "unlimited")
      << "/cycle): " << counters_.reads << " reads, " << counters_.writes << " writes, " << counters_.refused
      << " refused, avg " << (sent ? static_cast<double>(counters_.wait_cycles) / sent : 0.0)
      << " cycles queued";
  if (describe_backend_) {
    std::ostringstream inner;
    arbiter_->backend_->describe(inner);
    if (!inner.str().empty()) out << "; " << inner.str();
  }
}
