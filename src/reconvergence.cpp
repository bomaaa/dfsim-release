#include "reconvergence.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "buffer_node.h"
#include "const_node.h"
#include "source_node.h"

namespace {

struct WalkResult {
  ForkNode* fork = nullptr;  // non-null iff resolved to a real (fanout>=2) fork
  int cost = 0;
  std::string note;  // populated iff fork == nullptr
};

// Walks one join operand's channel backward. `producer_of` maps a channel
// to the node that owns it as an output (built once in
// analyze_reconvergence, from every node's own outputs_view()).
WalkResult walk_back(const Channel* start,
                      const std::unordered_map<const Channel*, Node*>& producer_of) {
  int cost = 0;
  const Channel* current = start;
  // Guards against a feedback loop (explicitly legal in this model, e.g.
  // an accumulator through a buffer -- §9.5) walking backward forever:
  // every well-formed graph has a finite number of channels, so revisiting
  // one means we're on a cycle, not making progress toward a fork.
  std::unordered_set<const Channel*> visited;

  for (;;) {
    if (!visited.insert(current).second) {
      return {nullptr, cost, "operand's path contains a feedback loop"};
    }
    auto it = producer_of.find(current);
    if (it == producer_of.end()) {
      return {nullptr, cost, "internal: channel has no known producer"};
    }
    Node* producer = it->second;

    if (producer->is_fork()) {
      auto* fork = static_cast<ForkNode*>(producer);
      if (fork->outputs_view().size() >= 2) {
        return {fork, cost, ""};
      }
      // Degenerate fanout=1 fork (--keep-wires passthrough): zero-cost
      // hop, not a branch point -- keep walking through its own input.
      current = fork->input_ports().front().second;
      continue;
    }

    if (auto* alu = dynamic_cast<AluNode*>(producer)) {
      if (alu->arity() >= 2) {
        return {nullptr, cost,
                "operand passes through another join ('" + alu->name() + "') first"};
      }
      cost += alu->latency();
      current = alu->input_ports().front().second;
      continue;
    }

    if (dynamic_cast<BufferNode*>(producer)) {
      cost += 1;
      current = producer->input_ports().front().second;
      continue;
    }

    if (dynamic_cast<SourceNode*>(producer) || dynamic_cast<ConstNode*>(producer)) {
      return {nullptr, cost,
              "no fork upstream (operand originates from '" + producer->name() + "')"};
    }

    // SinkNode has no outputs and can never be a producer; nothing else
    // exists in this model. Defensive only.
    return {nullptr, cost, "internal: unexpected producer kind for '" + producer->name() + "'"};
  }
}

}  // namespace

std::vector<JoinImbalance> analyze_reconvergence(const Graph& g) {
  std::unordered_map<const Channel*, Node*> producer_of;
  for (auto& np : g.nodes) {
    const auto& outs = np->outputs_view();
    for (size_t i = 0; i < outs.size(); ++i) producer_of[&outs[i]] = np.get();
  }

  std::vector<JoinImbalance> result;
  for (auto& np : g.nodes) {
    auto* alu = dynamic_cast<AluNode*>(np.get());
    if (!alu || alu->arity() < 2) continue;

    std::vector<WalkResult> branches;
    for (auto& port : alu->input_ports()) branches.push_back(walk_back(port.second, producer_of));

    JoinImbalance ji;
    ji.join = alu;

    // Group operand indices by resolved fork (nullptr excluded -- an
    // operand with no fork can never be part of a reconvergence group),
    // then take the *largest* group. Not "all operands must agree": e.g.
    // ffma's common `x*x + c` shape has operands a and b sharing a fork
    // while c is an unrelated third input -- reporting nothing just
    // because c doesn't participate would miss exactly this case.
    std::unordered_map<ForkNode*, std::vector<int>> by_fork;
    for (size_t i = 0; i < branches.size(); ++i) {
      if (branches[i].fork) by_fork[branches[i].fork].push_back(static_cast<int>(i));
    }
    ForkNode* best_fork = nullptr;
    const std::vector<int>* best_group = nullptr;
    for (auto& [fork, indices] : by_fork) {
      if (indices.size() >= 2 && (!best_group || indices.size() > best_group->size())) {
        best_fork = fork;
        best_group = &indices;
      }
    }

    if (best_group) {
      ji.has_reconvergence = true;
      ji.fork = best_fork;
      ji.member_ports = *best_group;
      for (int idx : ji.member_ports) ji.branch_cost.push_back(branches[idx].cost);
      if (ji.member_ports.size() < branches.size()) {
        static const char* const kPortLabel[] = {"a", "b", "c"};
        std::string excluded;
        for (size_t i = 0; i < branches.size(); ++i) {
          if (std::find(ji.member_ports.begin(), ji.member_ports.end(), static_cast<int>(i)) !=
              ji.member_ports.end()) {
            continue;
          }
          if (!excluded.empty()) excluded += "; ";
          excluded += std::string("port ") + kPortLabel[i] + " not included (" +
                      (branches[i].fork ? "uses a different fork" : branches[i].note) + ")";
        }
        ji.note = excluded;
      }
    } else {
      ji.has_reconvergence = false;
      for (auto& b : branches) {
        if (!b.fork) {
          ji.note = b.note;
          break;
        }
      }
      if (ji.note.empty()) ji.note = "operands resolve to different forks, no group of 2+ shares one";
    }
    result.push_back(std::move(ji));
  }
  return result;
}
