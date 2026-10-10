#pragma once
#include <vector>

#include "node.h"

// Runs the combinational-loop check (§6.2: Tarjan SCC over the node graph;
// every SCC of size > 1, or a self-loop, must contain >= 1 stateful node)
// and computes the Phase-A topo order (§5 Phase A: edges into a Fork are
// the only ordering dependency -- every other node's valid_out is a pure
// function of its own committed state). Throws LoadError naming the
// offending node(s) on a combinational-loop violation.
//
// `adjacency[i]` lists the Node*s that `nodes[i]` has a directed edge to
// (i.e. adjacency indices correspond 1:1 with `nodes` indices). Shared by
// every DOT-dialect loader (load_from_dot, load_from_mapped_dot, ...) so
// the loop-check and topo-order logic never drifts between them.
std::vector<Node*> validate_and_order_topology(const std::vector<Node*>& nodes,
                                                const std::vector<std::vector<Node*>>& adjacency);
