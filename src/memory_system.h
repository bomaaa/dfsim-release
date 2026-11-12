#pragma once
#include <map>
#include <memory>
#include <ostream>
#include <string>

#include "io_config.h"
#include "memory_region.h"
#include "timing_model.h"

// Program mode (program.h): every region and cache declared in a --system
// file, built once and shared by every kernel launch and DMA transfer of
// the program, so memory contents and memory timing state (open rows,
// coalescer buffers, queued writes) carry over from one launch to the
// next. Regions are built exactly as a graph would build them
// (region_timing.h); a timing=fixed region has no shared model (each node
// keeps its own fixed latency, and DMA treats it as instant).
struct MemorySystem {
  explicit MemorySystem(IoConfig config);

  // Throw LoadError naming the --system file's missing declaration.
  MemoryRegion* region(const std::string& name);
  IMemoryTimingModel* cache(const std::string& name);

  RegionConfig::Timing timing_of(const std::string& region) const { return config.regions.at(region).timing; }
  void tick(uint64_t cycle);  // every shared model, idempotent per cycle like the models themselves
  void describe(std::ostream& out) const;

  IoConfig config;  // region and cache directives of the --system file
  std::map<std::string, std::unique_ptr<MemoryRegion>> regions;
  struct Cache {
    std::string region;
    std::unique_ptr<IMemoryTimingModel> model;
  };
  std::map<std::string, Cache> caches;
};
