#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <ostream>

// Abstraction boundary between a MemLoadNode/MemStoreNode's own per-tile
// bookkeeping (max_outstanding_, the address-generation sequence) and WHEN
// a given access actually completes -- see memory_region.h's
// shared_timing()/Graph::private_timing_models and the Ramulator2-backed
// memory timing model plan. Exactly one implementation is always compiled
// in (FixedLatencyTimingModel, below, today's original behavior); a
// second, Ramulator2-backed implementation (ramulator_timing_model.h)
// exists only when built WITH_RAMULATOR=1.
//
// Deliberately ASYMMETRIC between read and write, not one try_issue with
// a usually-empty callback -- this makes "writes are posted" a
// compile-time-visible fact a future implementer can't quietly violate:
//   - try_issue_read's on_complete fires exactly once, asynchronously,
//     from inside some LATER tick() call -- never synchronously inside
//     try_issue_read itself, and never at all if try_issue_read returned
//     false. Different addresses are not guaranteed to complete in issue
//     order (see MemLoadNode's own re-sequencing).
//   - try_issue_write has NO completion callback. true means the backend
//     has accepted it NOW and the caller applies it to MemoryRegion
//     itself, synchronously, in the same call -- nothing ever waits for a
//     write to actually land in DRAM (matches both dfsim's original
//     no-write-latency choice and Ramulator2's own gem5-integration
//     convention; see the memory timing model plan's "Confirmed
//     decisions").
//
// Every method below is COMMIT-PHASE-ONLY (Phase C). A real backend
// (Ramulator2's receive_external_requests) has no peek-only or cancel
// operation, so a successful try_issue_* call is an irreversible real
// enqueue. Calling these from propagate_ready()/Phase B -- which can run
// to a fixed point and re-invoke the same node's propagate_ready()
// several times in one cycle -- would double-enqueue, or enqueue for an
// edge that doesn't end up firing. tick() itself has no side effect
// beyond advancing the backend's own clock, but by convention is also
// only ever called from commit(), once per node per cycle; an
// implementation shared by several nodes (one MemoryRegion's
// shared_timing(), referenced by every node using that region) must make
// tick() idempotent per dfsim cycle so N nodes sharing one model still
// advance its real clock exactly once (see FixedLatencyTimingModel::tick
// below for the pattern).
class IMemoryTimingModel {
 public:
  virtual ~IMemoryTimingModel() = default;

  virtual void tick(uint64_t dfsim_cycle) = 0;
  virtual bool try_issue_read(uint32_t addr, std::function<void()> on_complete) = 0;
  virtual bool try_issue_write(uint32_t addr) = 0;
  // An accumulating store (mem=store accumulate=f32): a read-modify-write
  // of addr, posted like a write. By default one write access (an
  // accumulator SRAM, or a backend that does the add itself); a model in
  // front of plain DRAM overrides it to also read the line
  // (LineTimingModel). The caller applies the add to MemoryRegion itself.
  virtual bool try_issue_accumulate(uint32_t addr) { return try_issue_write(addr); }
  // One-line summary of the traffic this model accepted, for --stats'
  // memory-region section; a model with nothing to report prints nothing.
  virtual void describe(std::ostream& /*out*/) const {}
};

// Default, always-compiled backend: the original fixed-latency,
// unbounded-outstanding model that used to be hardcoded directly inside
// MemLoadNode/MemStoreNode. try_issue_read always accepts and schedules
// on_complete for exactly `latency` cycles after the cycle it's called
// in; try_issue_write always accepts immediately. No backpressure of its
// own -- the only gate on issuance remains each node's own
// max_outstanding_, completely unchanged by this refactor.
class FixedLatencyTimingModel : public IMemoryTimingModel {
 public:
  explicit FixedLatencyTimingModel(uint32_t latency) : latency_(latency) {}

  void tick(uint64_t dfsim_cycle) override {
    if (have_ticked_ && dfsim_cycle == last_ticked_cycle_) return;  // idempotent per cycle
    have_ticked_ = true;
    last_ticked_cycle_ = dfsim_cycle;
    while (!pending_.empty() && pending_.front().ready_cycle <= dfsim_cycle) {
      pending_.front().on_complete();
      pending_.pop_front();
    }
  }

  bool try_issue_read(uint32_t /*addr*/, std::function<void()> on_complete) override {
    pending_.push_back({last_ticked_cycle_ + latency_, std::move(on_complete)});
    return true;
  }

  bool try_issue_write(uint32_t /*addr*/) override { return true; }

 private:
  struct Pending {
    uint64_t ready_cycle;
    std::function<void()> on_complete;
  };

  uint32_t latency_;
  std::deque<Pending> pending_;
  uint64_t last_ticked_cycle_ = 0;
  bool have_ticked_ = false;
};
