#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "timing_model.h"

// Line-granular request coalescing in front of a region's shared backend
// (`region ... line_bytes=` in --io-config): what a load/store tile that
// fetches whole DRAM bursts, or a coalescer between several tiles and one
// channel, would present to the memory. Without it every 4-byte access is
// its own DRAM transaction, so a stream is capped by column-command
// spacing at ~1/16 of a 64-byte burst's bandwidth (see the mem_8x16
// experiment's findings).
//
// Reads: one backend read per line. A read to a line already in flight
// joins that line's miss entry; a read to a recently completed line (an
// LRU buffer of `buffer_lines`) completes one cycle later without a
// backend access. At most `miss_lines` lines are in flight; a read needing
// another one is refused (backpressure, exactly as a full backend would).
// With `prefetch` > 0, a miss or a first touch of a line also requests the
// next `prefetch` sequential lines, which the tile's own address generator
// could do since it knows its access sequence.
//
// Writes stay posted (timing_model.h): a write to a line with an open
// combining entry merges into it; otherwise a new entry opens, evicting
// the oldest into the backend write queue when all `write_lines` entries
// are taken. A fully written line, or one with no new write for
// `write_idle` cycles (the end of a stream), is queued at once. The queue
// drains into the backend in tick(); a write is refused only when the
// queue already holds `write_lines` lines the backend has not accepted.
// Timing only -- the caller still applies every write to MemoryRegion
// synchronously, so coalescing can never change what a later read sees.
struct LineTimingConfig {
  uint32_t line_bytes = 64;
  uint32_t buffer_lines = 8;
  uint32_t miss_lines = 32;
  uint32_t prefetch = 0;
  uint32_t write_lines = 8;
  uint32_t write_idle = 64;
};

class LineTimingModel : public IMemoryTimingModel {
 public:
  LineTimingModel(std::unique_ptr<IMemoryTimingModel> backend, LineTimingConfig cfg);

  void tick(uint64_t dfsim_cycle) override;
  bool try_issue_read(uint32_t addr, std::function<void()> on_complete) override;
  bool try_issue_write(uint32_t addr) override;
  // Read-modify-write: the line is read (merging with an in-flight or
  // buffered copy like any read) and the write combined as usual, so a
  // line of accumulating stores costs one line read and one line write.
  // The write does not wait for the read: the add is functional and
  // synchronous, so only the traffic, not the dependence, is modeled.
  bool try_issue_accumulate(uint32_t addr) override;
  void describe(std::ostream& out) const override;

  struct Counters {
    uint64_t reads = 0, line_reads = 0, merged = 0, buffer_hits = 0, prefetches = 0;
    uint64_t writes = 0, line_writes = 0, accumulates = 0;
  };
  const Counters& counters() const { return counters_; }

 private:
  struct Miss {
    std::vector<std::function<void()>> waiting;
  };
  struct WriteLine {
    uint64_t mask = 0;
    uint64_t last_write = 0;
  };

  uint32_t line_of(uint32_t addr) const { return addr & ~(cfg_.line_bytes - 1); }
  bool buffered(uint32_t line) const { return buffer_index_.count(line) != 0; }
  void touch_buffer(uint32_t line);
  bool issue_line(uint32_t line);
  void queue_prefetch(uint32_t line);
  void close_write(uint32_t line);

  std::unique_ptr<IMemoryTimingModel> backend_;
  LineTimingConfig cfg_;
  uint64_t full_mask_;
  uint64_t cycle_ = 0;
  bool have_ticked_ = false;
  std::unordered_map<uint32_t, Miss> misses_;
  std::list<uint32_t> buffer_;  // most recently used first
  std::unordered_map<uint32_t, std::list<uint32_t>::iterator> buffer_index_;
  std::deque<std::pair<uint64_t, std::function<void()>>> hits_;  // ready cycle, callback
  std::deque<uint32_t> prefetch_queue_;
  std::unordered_set<uint32_t> prefetch_queued_;
  std::unordered_map<uint32_t, WriteLine> write_lines_;
  std::deque<uint32_t> write_order_;  // open combining entries, oldest first
  std::deque<uint32_t> write_queue_;  // closed lines awaiting the backend
  Counters counters_;
};
