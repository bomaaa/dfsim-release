#pragma once
#include <cstdint>
#include <vector>

#include "graph.h"

class TraceObserver;

enum class RunResult { Drained, MaxCyclesReached };

struct SimStats {
  RunResult result;
  uint64_t cycles;
};

// The §5 Phase A/B/C loop plus §6.3 termination check.
class Simulator {
 public:
  SimStats run(Graph& g, uint64_t max_cycles, const std::vector<TraceObserver*>& observers,
               bool verbose);
};
