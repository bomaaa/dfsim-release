#include "simulator.h"

#include <iostream>
#include <stdexcept>

#include "trace.h"

SimStats Simulator::run(Graph& g, uint64_t max_cycles, const std::vector<TraceObserver*>& observers,
                         bool verbose) {
  uint64_t cycle = 0;
  for (;;) {
    for (auto& np : g.nodes) np->begin_cycle(cycle);

    // Phase A: valid forward propagation, single pass in precomputed order.
    for (Node* n : g.topo_order) n->propagate_valid();

    // Phase B setup: optimistic ready=1 everywhere (§5 Phase B, step 1).
    for (auto& np : g.nodes) np->reset_ready_outputs();

    // Phase B: ready backward propagation, fixed-point iteration.
    size_t passes = 0;
    bool changed = true;
    while (changed && passes < g.nodes.size()) {
      changed = false;
      for (auto& np : g.nodes) {
        if (np->propagate_ready()) changed = true;
      }
      passes++;
    }
    if (changed) {
      // Provably impossible per §5 Phase B (monotonically decreasing over a
      // finite boolean lattice) -- a simulator bug, not a graph problem.
      throw std::logic_error(
          "internal simulator error: Phase B ready propagation did not converge within "
          "|V| passes");
    }

    for (TraceObserver* obs : observers) obs->log_cycle(cycle, g);

    // Phase C: commit, using the now-fully-settled fired_in/fired_out.
    for (auto& np : g.nodes) np->commit(cycle);

    cycle++;

    bool all_sources_exhausted = true;
    for (auto& np : g.nodes) {
      if (!np->exhausted()) { all_sources_exhausted = false; break; }
    }
    // A node fed only by constants (a buffer behind a const) always holds a
    // copy of one, which is not data in transit.
    bool no_tokens = true;
    for (size_t i = 0; i < g.nodes.size(); ++i) {
      if (g.nodes[i]->has_token() && !(i < g.const_fed.size() && g.const_fed[i])) { no_tokens = false; break; }
    }

    if (all_sources_exhausted && no_tokens) {
      if (verbose) std::cerr << "drained after " << cycle << " cycles\n";
      return {RunResult::Drained, cycle};
    }
    if (cycle >= max_cycles) {
      std::cerr << "likely deadlock/livelock: reached --max-cycles=" << max_cycles
                << " without draining\n";
      std::cerr << "nodes still showing a token (valid_out or occupied):\n";
      for (size_t i = 0; i < g.nodes.size(); ++i) {
        if (g.nodes[i]->has_token() && !(i < g.const_fed.size() && g.const_fed[i])) {
          std::cerr << "  " << g.nodes[i]->name() << "\n";
        }
      }
      return {RunResult::MaxCyclesReached, cycle};
    }
  }
}
