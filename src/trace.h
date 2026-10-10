#pragma once
#include <cstdint>

class Graph;

// Optional per-cycle trace hook (§5.1): an observer/callback list, decoupled
// from the core loop rather than woven into node classes. Called once per
// cycle, right after Phase B settles and before Phase C commits -- so
// implementations see this cycle's valid/ready/data, not yet-applied
// next-state. CsvTraceSink (trace_csv.h) and VcdTraceSink (trace_vcd.h) are
// the two concrete observers.
class TraceObserver {
 public:
  virtual ~TraceObserver() = default;
  virtual void log_cycle(uint64_t cycle, Graph& g) = 0;
};
