#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "elastic_fifo.h"
#include "intermittent_gate.h"
#include "node.h"

// §2.6: Source behaves like an ER whose producer is the input file instead
// of an upstream edge. The file is fully pre-loaded (as a value list) at
// load time; "has a next line" becomes cursor_ < values_.size(). Reusing
// ElasticFifo(depth=1) for the internal slot means the refill logic is just
// an ordinary fired_in decided by fifo_.ready_in(consumer's ready) &&
// has_next() -- exactly the same gating an ordinary ER applies to its
// upstream, so the source is never more than one token ahead of what has
// been consumed.
//
// Composes an IntermittentGate (--io-config's rate= directive) so a
// source can optionally withhold `valid` on an adjustable ratio even when
// it otherwise has data ready -- a default-constructed RateConfig{} (the
// `rate` ctor parameter's default) is RateMode::Elastic, always active,
// zero behavior change from before this was added.
class SourceNode : public Node {
 public:
  SourceNode(std::string name, std::vector<uint32_t> values, RateConfig rate = {});

  void begin_cycle(uint64_t cycle) override { gate_.begin_cycle(cycle); }
  void propagate_valid() override;
  bool propagate_ready() override;
  void commit(uint64_t cycle) override;
  bool is_stateful() const override { return true; }
  bool has_token() const override { return fifo_.valid_out(); }
  void collect_stats(StatsRecorder& rec) const override;

  // All lines drained from the file AND the last loaded value has drained.
  bool exhausted() const override { return cursor_ >= values_.size() && !fifo_.valid_out(); }

  // Introspection only (--stats' pipelining-efficiency baseline: the
  // longest input stream sets a throughput-only lower bound on drain time).
  size_t total_values() const { return values_.size(); }

 private:
  ElasticFifo fifo_{1};
  std::vector<uint32_t> values_;
  size_t cursor_ = 0;
  IntermittentGate gate_;
};
