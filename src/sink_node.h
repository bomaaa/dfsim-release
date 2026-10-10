#pragma once
#include <cstdint>
#include <fstream>
#include <string>

#include "intermittent_gate.h"
#include "node.h"

// §2.3: Sink has trivial state (a counter) and exerts no backpressure --
// ready_in = 1 always, *unless* configured otherwise via --io-config's
// rate= directive (IntermittentGate). A default-constructed RateConfig{}
// (the `rate` ctor parameter's default) is RateMode::Elastic, always
// active -- zero behavior change from before this was added.
class SinkNode : public Node {
 public:
  SinkNode(std::string name, std::string file_path, int expect_count, RateConfig rate = {});

  void begin_cycle(uint64_t cycle) override { gate_.begin_cycle(cycle); }
  void propagate_valid() override {}
  bool propagate_ready() override;
  void commit(uint64_t cycle) override;
  bool is_stateful() const override { return false; }
  bool has_token() const override { return false; }
  std::vector<std::pair<std::string, const Channel*>> input_ports() const override {
    return {{"in", in_}};
  }

  void set_input(Channel* in) { in_ = in; }
  uint64_t received_count() const { return received_; }
  const std::string& file_path() const { return file_path_; }
  int expect_count() const { return expect_count_; }

  // --stats' pipeline-latency detection: true iff this cycle's settled
  // Phase A/B state will deliver a token on the commit that follows.
  bool would_fire() const { return in_->valid && in_->ready; }

 private:
  Channel* in_ = nullptr;
  std::string file_path_;
  std::ofstream file_;
  int expect_count_;  // -1 if not set
  uint64_t received_ = 0;
  IntermittentGate gate_;
};
