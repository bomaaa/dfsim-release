#include "topology.h"

#include <algorithm>
#include <functional>
#include <unordered_map>

#include "errors.h"

std::vector<Node*> validate_and_order_topology(const std::vector<Node*>& nodes,
                                                const std::vector<std::vector<Node*>>& adjacency) {
  size_t n = nodes.size();
  std::unordered_map<Node*, size_t> idx_of;
  idx_of.reserve(n);
  for (size_t i = 0; i < n; ++i) idx_of[nodes[i]] = i;

  std::vector<std::vector<size_t>> adj(n);
  for (size_t i = 0; i < n; ++i) {
    adj[i].reserve(adjacency[i].size());
    for (Node* v : adjacency[i]) adj[i].push_back(idx_of.at(v));
  }

  // --- Combinational-loop check (§6.2): Tarjan SCC over the node graph -----
  // Must run BEFORE the Phase-A topo order below: a fork-only cycle is
  // exactly the kind of graph this check exists to reject with a clear
  // message, and it would otherwise make the topo-order Kahn's-algorithm
  // pass below fail its own internal assertion instead.
  for (size_t i = 0; i < n; ++i) {
    for (size_t v : adj[i]) {
      if (v == i && !nodes[i]->is_stateful()) {
        throw LoadError("combinational loop: node '" + nodes[i]->name() +
                         "' has a self-loop with no stateful (source/buffer/alu) element");
      }
    }
  }

  {
    std::vector<int> index(n, -1), lowlink(n, -1);
    std::vector<bool> onstack(n, false);
    std::vector<size_t> stack;
    int idx_counter = 0;
    std::vector<std::vector<size_t>> sccs;

    std::function<void(size_t)> strongconnect = [&](size_t v) {
      index[v] = lowlink[v] = idx_counter++;
      stack.push_back(v);
      onstack[v] = true;
      for (size_t w : adj[v]) {
        if (index[w] == -1) {
          strongconnect(w);
          lowlink[v] = std::min(lowlink[v], lowlink[w]);
        } else if (onstack[w]) {
          lowlink[v] = std::min(lowlink[v], index[w]);
        }
      }
      if (lowlink[v] == index[v]) {
        std::vector<size_t> scc;
        size_t w;
        do {
          w = stack.back();
          stack.pop_back();
          onstack[w] = false;
          scc.push_back(w);
        } while (w != v);
        sccs.push_back(std::move(scc));
      }
    };
    for (size_t i = 0; i < n; ++i) {
      if (index[i] == -1) strongconnect(i);
    }

    for (auto& scc : sccs) {
      if (scc.size() <= 1) continue;
      bool has_stateful = false;
      for (size_t v : scc) {
        if (nodes[v]->is_stateful()) { has_stateful = true; break; }
      }
      if (!has_stateful) {
        std::string names;
        for (size_t v : scc) {
          if (!names.empty()) names += ", ";
          names += nodes[v]->name();
        }
        throw LoadError("combinational loop detected with no stateful (source/buffer/alu) "
                         "node in the cycle: [" + names + "]");
      }
    }
  }

  // --- Phase-A topo order (§5 Phase A): edges into a Fork create the only --
  // --- ordering dependency; every other node's valid_out is a pure -------
  // --- function of its own committed state. Safe to assume acyclic now: ---
  // --- the SCC check above already rejected any real cycle. ---------------
  std::vector<Node*> topo_order;
  {
    std::vector<int> indeg(n, 0);
    std::vector<std::vector<size_t>> fork_adj(n);
    for (size_t i = 0; i < n; ++i) {
      for (size_t v : adj[i]) {
        if (nodes[v]->is_fork()) {
          fork_adj[i].push_back(v);
          indeg[v]++;
        }
      }
    }
    std::vector<size_t> queue;
    for (size_t i = 0; i < n; ++i) if (indeg[i] == 0) queue.push_back(i);
    std::vector<size_t> order;
    for (size_t qi = 0; qi < queue.size(); ++qi) {
      size_t u = queue[qi];
      order.push_back(u);
      for (size_t v : fork_adj[u]) {
        if (--indeg[v] == 0) queue.push_back(v);
      }
    }
    if (order.size() != n) {
      throw LoadError("internal error: cycle detected among fork-only Phase-A ordering "
                       "(should be impossible now that the combinational-loop check passed)");
    }
    topo_order.reserve(n);
    for (size_t idx : order) topo_order.push_back(nodes[idx]);
  }

  return topo_order;
}
