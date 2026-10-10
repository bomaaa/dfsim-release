#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

#include "timing_model.h"

// Sparse, word-granular (4-byte) functional backing store for one named
// memory region, shared by every MemLoadNode/MemStoreNode that references
// it (see Graph::mem_regions). Deliberately "instant": read32/write32 are
// always a same-call functional access with NO latency of their own --
// every node decides WHEN to call them, by consulting an
// IMemoryTimingModel (see timing_model.h and shared_timing() below) --
// this is exactly the split the original memory-mapped-IO plan named as
// its extension point, now realized: MemoryRegion's read32/write32
// contract (what's actually in memory) never needed to change when the
// Ramulator2-backed timing model was added.
//
// Sparse (unordered_map, not a dense array) because real address spaces
// (a benchmark's `base=` is typically nonzero, and the AG tile's own
// address width can be large) have large gaps from a nonzero base, and a
// benchmark typically touches a small, scattered fraction of that space --
// a dense array would be both wasteful and, for a full 32-bit address
// space, outright infeasible.
class MemoryRegion {
 public:
  explicit MemoryRegion(std::string name) : name_(std::move(name)) {}

  // Never-written addresses read as 0. addr need not be word-aligned from
  // this class's own point of view (callers are expected to only ever
  // pass word-aligned byte addresses, per AddressGenerator's
  // word_bytes-scaled formula, but this class itself doesn't enforce
  // alignment -- see mem_image.cpp for where misaligned *file* input is
  // rejected as a LoadError).
  uint32_t read32(uint32_t addr) const {
    auto it = words_.find(addr);
    return it == words_.end() ? 0u : it->second;
  }
  void write32(uint32_t addr, uint32_t data) { words_[addr] = data; }

  const std::string& name() const { return name_; }
  size_t word_count() const { return words_.size(); }  // introspection, --stats

  // Exposed for mem_image.cpp's load_mem_image/dump_mem_image (free
  // functions, not methods here -- keeps file-IO/LoadError concerns out of
  // this class, matching hex_file.h's own "shared by every loader, lives
  // in its own file" precedent).
  std::unordered_map<uint32_t, uint32_t>& words_mut() { return words_; }
  const std::unordered_map<uint32_t, uint32_t>& words_view() const { return words_; }

  // nullptr (the default) means every MemLoadNode/MemStoreNode
  // referencing this region uses its own PRIVATE FixedLatencyTimingModel
  // (today's original per-node latency= behavior, owned by
  // Graph::private_timing_models). Non-null -- set exactly once, when
  // --io-config's `region <name> timing=ramulator` directive is resolved
  // on first reference (see graph.cpp/mapped_graph.cpp's
  // get_or_create_region) -- means every node referencing this region
  // instead shares ONE simulated DRAM channel's worth of real timing and
  // contention. latency= on an individual mem= line referencing a region
  // with a non-null shared_timing() is rejected as a LoadError
  // (meaningless once DRAM timing determines completion); max_outstanding=
  // keeps applying per node regardless (a tile-level concept, independent
  // of which backend the region's timing model uses).
  void set_shared_timing(std::unique_ptr<IMemoryTimingModel> t) { shared_timing_ = std::move(t); }
  IMemoryTimingModel* shared_timing() const { return shared_timing_.get(); }

 private:
  std::string name_;
  std::unordered_map<uint32_t, uint32_t> words_;
  std::unique_ptr<IMemoryTimingModel> shared_timing_;
};
