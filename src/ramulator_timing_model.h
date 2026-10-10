#pragma once
#include <memory>
#include <string>

#include "timing_model.h"

// Always included by graph.cpp/mapped_graph.cpp, regardless of whether
// this binary was built WITH_RAMULATOR=1 -- this header itself has ZERO
// Ramulator2 header dependency (see the memory timing model plan's
// three-file split: this header, the real ramulator_timing_model.cpp
// compiled only under WITH_RAMULATOR=1, and
// ramulator_timing_model_stub.cpp compiled only in the default build).
struct RamulatorTimingConfig {
  std::string region_name;   // for error messages only
  std::string yaml_path;     // output of `python3 -m ramulator export <script>.py -o <path>`
  double clock_ns = 0.0;     // dfsim's own cycle duration, in nanoseconds
};

// Throws LoadError (errors.h) on any failure -- an unreadable/invalid
// config file, or (the stub build's case) this binary simply not having
// been built WITH_RAMULATOR=1 at all.
std::unique_ptr<IMemoryTimingModel> make_ramulator_timing_model(const RamulatorTimingConfig& cfg);
