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
  // One cycle (phases A, B, C) at absolute cycle `cycle`; true once the
  // graph has drained (every source exhausted, no token anywhere) after
  // it. run() is a loop over this from cycle 0; program mode (program.h)
  // steps one launch at a time on the program's own clock.
  bool step(Graph& g, uint64_t cycle, const std::vector<TraceObserver*>& observers = {});
};
