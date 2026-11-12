#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

#include "timing_model.h"

// Several request sources sharing one region's backend (`cache` directives
// in --io-config): each source reaches the backend through its own
// LinkPort, a FIFO with a fixed one-way latency and a per-cycle forward
// rate, and one LinkArbiter forwards the ports' requests into the backend
// round robin. A stand-in for the interconnect between caches and memory
// channels, until a real NoC model replaces it.
//
// A request accepted by a port in cycle t reaches the backend no earlier
// than cycle t + latency (latency >= 1: arbitration takes a cycle), so the
// order in which nodes commit within a cycle can never change when a
// request is forwarded. A read's completion travels back the same
// latency. A port refuses a request while it already holds `queue`
// requests it has not forwarded (backpressure to its cache). Each cycle
// the arbiter forwards from every port, starting one port further each
// cycle, at most `rate` requests per port (0 = unlimited), the oldest
// first; a request the backend refuses stays at the head of its port and
// blocks only that port, so other ports (which may target other channels)
// still get their turn.
struct LinkConfig {
  uint32_t latency = 1;
  uint32_t rate = 1;
  uint32_t queue = 16;
};

class LinkPort;

class LinkArbiter {
 public:
  explicit LinkArbiter(std::unique_ptr<IMemoryTimingModel> backend) : backend_(std::move(backend)) {}
  void tick(uint64_t dfsim_cycle);  // idempotent per cycle
  const IMemoryTimingModel& backend() const { return *backend_; }

 private:
  friend class LinkPort;
  std::unique_ptr<IMemoryTimingModel> backend_;
  std::vector<LinkPort*> ports_;
  size_t next_port_ = 0;
  uint64_t cycle_ = 0;
  bool have_ticked_ = false;
};

class LinkPort : public IMemoryTimingModel {
 public:
  // describe_backend: also report the shared backend's own counters (one
  // port per arbiter does, so the backend is reported exactly once).
  LinkPort(std::shared_ptr<LinkArbiter> arbiter, LinkConfig cfg, bool describe_backend = false);
  ~LinkPort() override;

  void tick(uint64_t dfsim_cycle) override;  // ticks the shared arbiter
  bool try_issue_read(uint32_t addr, std::function<void()> on_complete) override;
  bool try_issue_write(uint32_t addr) override;
  void describe(std::ostream& out) const override;

  struct Counters {
    uint64_t reads = 0, writes = 0, refused = 0, wait_cycles = 0;
  };
  const Counters& counters() const { return counters_; }

 private:
  friend class LinkArbiter;
  struct Request {
    uint64_t ready;  // first cycle it may be forwarded
    uint32_t addr;
    bool is_read;
    std::function<void()> on_complete;
  };
  void forward(uint64_t cycle);  // up to cfg_.rate ready requests into the backend
  void deliver(uint64_t cycle);  // completions whose return latency has passed

  std::shared_ptr<LinkArbiter> arbiter_;
  LinkConfig cfg_;
  bool describe_backend_;
  std::deque<Request> queue_;
  std::deque<std::pair<uint64_t, std::function<void()>>> responses_;  // ready cycle, callback
  Counters counters_;
};
