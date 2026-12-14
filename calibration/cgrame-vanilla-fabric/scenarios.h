// Stimulus of the whole-fabric check, shared by the RTL harness and (parsed
// by) dfsim_side.py. Each port has a duty gate, dfsim's rate=duty: active
// iff cycle % period < active. An input offers its next token while
// active; an output is stopped while not active.
#pragma once
#include <cstdint>

struct Duty {
  uint32_t active, period;
  bool on(uint64_t c) const { return c % period < active; }
};

struct Scenario {
  const char* name;
  Duty in[2];
  Duty out[2];
};

// SCENARIO name in0 in1 out0 out1   (each as active/period)
static const Scenario kScenarios[] = {
    {"stream", {{1, 1}, {1, 1}}, {{1, 1}, {1, 1}}},
    {"slow_inputs", {{2, 3}, {3, 5}}, {{1, 1}, {1, 1}}},
    {"stalled_outputs", {{1, 1}, {1, 1}}, {{1, 2}, {3, 7}}},
    {"mixed", {{3, 4}, {1, 2}}, {{5, 6}, {2, 9}}},
};
