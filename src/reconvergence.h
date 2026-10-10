#pragma once
#include <string>
#include <vector>

#include "alu_node.h"
#include "fork_node.h"
#include "graph.h"

// Static (no simulation needed) reconvergent-path analysis: for every
// multi-operand ALU (a "join") in the graph, walks each operand's channel
// backward to find whether all of that join's operands share the same
// *nearest* fork ancestor -- a real, fanout>=2 fork, the only kind of node
// that actually replicates one token into diverging branches in this
// model (a degenerate fanout=1 fork, as used by --keep-wires, is just a
// zero-cost passthrough hop, not a branch point, and is walked through
// rather than treated as an ancestor).
//
// If every operand resolves to the same fork, this reports the structural
// (best-case, zero-contention) cycle cost from that fork to the join for
// each branch -- 1 cycle per buffer/register hop, an ALU's own `latency()`
// per unary-ALU hop, 0 for forks/consts -- and the imbalance (max - min)
// between them. This is a LOWER BOUND on what a real run will show: it
// assumes no backpressure and no contention for a resource shared with
// unrelated traffic elsewhere in the graph, neither of which this static
// walk can see at all (see README's "Reconvergent-path imbalance" for the
// full rationale, and AluNode::collect_stats's straggler_a/b/c tallies
// for the complementary *observed* half of the picture).
//
// Deliberately a best-effort, common-case walk, not a general multi-hop
// reconvergence solver: it stops (reporting why, not a number) the moment
// an operand's path passes through another join first (ambiguous which of
// that join's own inputs to keep following -- it's independently analyzed
// as its own join anyway), contains a feedback loop, or never reaches a
// fork at all (an operand fed directly by an input/constant).
//
// Not every operand of a join needs to share the fork for this to be
// worth reporting: ffma's very common `x*x + c` shape has exactly two of
// its three operands (a, b) sharing a fork, with c an unrelated third
// input -- excluding the whole join just because c doesn't participate
// would throw away exactly the case this analysis exists to find. So this
// reports the *largest* group of operands (>= 2) that do share a single
// fork, if any, not "all operands or nothing." Since arity is at most 3
// in this project (alu_ops.h), at most one such group can ever exist per
// join (two disjoint reconvergent pairs would need a 4th operand).
struct JoinImbalance {
  AluNode* join = nullptr;
  bool has_reconvergence = false;
  ForkNode* fork = nullptr;         // valid iff has_reconvergence
  std::vector<int> member_ports;    // 0-based operand indices sharing `fork`, size >= 2, sorted
  std::vector<int> branch_cost;     // aligned with member_ports
  std::string note;                 // explains a non-participating operand, or why nothing resolved
};

std::vector<JoinImbalance> analyze_reconvergence(const Graph& g);
