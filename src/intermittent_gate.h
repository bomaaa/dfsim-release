#pragma once
#include <cstdint>
#include <random>

// Three rate modes an IO-capable node (SourceNode, SinkNode, MemLoadNode,
// MemStoreNode) can be configured with, via --io-config:
//   Elastic: always active -- today's unmodified behavior.
//   Random:  a seeded per-cycle Bernoulli probability `p` of being active.
//   Duty:    a deterministic "active `active` of every `period` cycles"
//            pattern (cycle % period < active).
enum class RateMode { Elastic, Random, Duty };

struct RateConfig {
  RateMode mode = RateMode::Elastic;
  double p = 1.0;              // Random only
  uint64_t seed = 0;           // Random only
  uint32_t active = 1;         // Duty only
  uint32_t period = 1;         // Duty only
};

// Composed (not inherited -- same "one reusable primitive" shape as
// ElasticFifo, see elastic_fifo.h) by every IO-capable node type. Decides,
// independent of the ordinary valid/ready elastic handshake, whether a
// node may present valid (source side) / assert ready (sink side) at all
// this cycle. RateMode::Elastic's active() is always true -- a
// default-constructed RateConfig{} costs nothing and changes nothing.
class IntermittentGate {
 public:
  explicit IntermittentGate(RateConfig cfg) : cfg_(cfg), rng_(cfg.seed) {}

  // Must be called exactly once per cycle, before any propagate_valid()/
  // propagate_ready() call that reads active() -- draws (and CACHES) this
  // cycle's decision exactly once. Phase B's fixed-point iteration can
  // call propagate_ready() several times in one cycle; it must see a
  // stable value on every call, not a freshly-redrawn one each time (that
  // would make "ready" not a pure function of already-settled state,
  // breaking Phase B's convergence guarantee).
  void begin_cycle(uint64_t cycle) {
    switch (cfg_.mode) {
      case RateMode::Elastic:
        active_ = true;
        break;
      case RateMode::Duty:
        active_ = (cycle % cfg_.period) < cfg_.active;
        break;
      case RateMode::Random:
        active_ = std::bernoulli_distribution(cfg_.p)(rng_);
        break;
    }
  }

  bool active() const { return active_; }

 private:
  RateConfig cfg_;
  std::mt19937_64 rng_;
  bool active_ = true;
};
