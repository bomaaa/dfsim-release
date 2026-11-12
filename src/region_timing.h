#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "io_config.h"
#include "timing_model.h"

// The timing models a `region` directive gives its MemoryRegion: the
// region's own model (nullptr for timing=fixed: each node then keeps its
// own private fixed latency) and one model per `cache` directive naming
// the region, in declaration order. Without caches the region model is
// the backend itself, behind its line coalescer if line_bytes= is set.
// With caches, the backend sits behind a LinkArbiter (link_arbiter.h):
// the region model is the region's own port (latency 1, unlimited rate)
// behind the region's coalescer, if any, and each cache is a coalescer,
// if it sets line_bytes=, behind its own port. Used by both DOT dialects'
// loaders so they can never disagree on how a region's backend is built.
// Throws LoadError like make_ramulator_timing_model.
struct RegionTiming {
  std::unique_ptr<IMemoryTimingModel> region;
  std::vector<std::pair<std::string, std::unique_ptr<IMemoryTimingModel>>> caches;
};
RegionTiming make_region_timing(const std::string& name, const RegionConfig& rc, const IoConfig& io_config);
