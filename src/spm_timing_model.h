#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

#include "timing_model.h"

// A banked scratchpad (`region ... timing=spm` in --io-config): words are
// interleaved across `banks` single-ported banks (bank = word address %
// banks), each serving one read or one write per cycle; a second access
// to a bank in the same cycle is refused (backpressure, as a full backend
// would). Reads complete `latency` cycles after issue; writes are posted.
// An accumulating store (try_issue_accumulate) is one access: the bank
// does its read-modify-write internally, as an accumulator SRAM does.
// Shared by every node and DMA engine using the region, so tiles and DMA
// compete for banks.
struct SpmConfig {
  uint32_t banks = 16;
  uint32_t latency = 1;
};

class SpmTimingModel : public IMemoryTimingModel {
 public:
  explicit SpmTimingModel(SpmConfig cfg) : cfg_(cfg), bank_stamp_(cfg.banks, 0) {}

  void tick(uint64_t dfsim_cycle) override;
  bool try_issue_read(uint32_t addr, std::function<void()> on_complete) override;
  bool try_issue_write(uint32_t addr) override;
  void describe(std::ostream& out) const override;

  struct Counters {
    uint64_t reads = 0, writes = 0, conflicts = 0;
  };
  const Counters& counters() const { return counters_; }

 private:
  bool claim(uint32_t addr);  // the access's bank, if still free this cycle

  SpmConfig cfg_;
  std::vector<uint64_t> bank_stamp_;  // cycle + 1 of each bank's last access (0 = never)
  std::deque<std::pair<uint64_t, std::function<void()>>> pending_;  // ready cycle, callback
  uint64_t cycle_ = 0;
  bool have_ticked_ = false;
  Counters counters_;
};
