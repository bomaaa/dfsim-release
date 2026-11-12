#include "stats.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "alu_node.h"
#include "memory_region.h"
#include "alu_ops.h"
#include "buffer_node.h"
#include "const_node.h"
#include "errors.h"
#include "fork_node.h"
#include "mem_load_node.h"
#include "mem_store_node.h"
#include "reconvergence.h"
#include "sink_node.h"
#include "source_node.h"

namespace {

enum class Kind { Source, Sink, Buffer, Fork, Alu, Const, MemLoad, MemStore, Other };

Kind classify(Node* n) {
  if (dynamic_cast<SourceNode*>(n)) return Kind::Source;
  if (dynamic_cast<SinkNode*>(n)) return Kind::Sink;
  if (dynamic_cast<BufferNode*>(n)) return Kind::Buffer;
  if (dynamic_cast<ForkNode*>(n)) return Kind::Fork;
  if (dynamic_cast<AluNode*>(n)) return Kind::Alu;
  if (dynamic_cast<ConstNode*>(n)) return Kind::Const;
  if (dynamic_cast<MemLoadNode*>(n)) return Kind::MemLoad;
  if (dynamic_cast<MemStoreNode*>(n)) return Kind::MemStore;
  return Kind::Other;
}

const char* kind_name(Kind k) {
  switch (k) {
    case Kind::Source: return "input";
    case Kind::Sink: return "output";
    case Kind::Buffer: return "buffer";
    case Kind::Fork: return "fork";
    case Kind::Alu: return "alu";
    case Kind::Const: return "const";
    case Kind::MemLoad: return "mem_load";
    case Kind::MemStore: return "mem_store";
    case Kind::Other: return "other";
  }
  return "other";
}

// Which counters a given node kind ever tallies -- used by write_csv to
// print a blank (not applicable) rather than a misleading 0 for counters
// that kind never reports at all. Mirrors the tally() calls in each
// type's collect_stats() override exactly (alu_node.cpp, buffer_node.cpp,
// fork_node.cpp, source_node.cpp, const_node.cpp).
bool counter_applies(Kind k, const std::string& name) {
  switch (k) {
    case Kind::Alu:
      return name == "firing" || name == "backpressured" || name == "starved_all" ||
             name == "starved_partial" || name == "busy" || name == "straggler_a" ||
             name == "straggler_b" || name == "straggler_c";
    case Kind::Buffer:
      return name == "empty" || name == "full" || name == "partial" || name == "stalled";
    case Kind::Fork:
      return name == "idle" || name == "firing" || name == "waiting_on_sibling";
    case Kind::Source:
      return name == "exhausted" || name == "blocked_backpressure" || name == "flowing" ||
             name == "idle";
    case Kind::Const:
      return name == "consumed" || name == "idle_unused";
    case Kind::MemLoad:
      return name == "exhausted" || name == "idle" || name == "blocked_backpressure" ||
             name == "flowing" || name == "mem_issued" || name == "outstanding_stall" ||
             name == "backend_stall";
    case Kind::MemStore:
      return name == "exhausted" || name == "idle" || name == "flowing" || name == "mem_write" ||
             name == "backend_stall";
    case Kind::Sink:
    case Kind::Other:
      return false;
  }
  return false;
}

double pct(uint64_t part, uint64_t total) {
  return total ? 100.0 * static_cast<double>(part) / static_cast<double>(total) : 0.0;
}

// All counter names any node type ever tallies, fixed order, shared by
// the CSV header and each row's columns.
constexpr const char* kCountCols[] = {
    "firing",  "backpressured",        "starved_all", "starved_partial",
    "busy",    "empty",                "full",        "partial",
    "stalled", "idle",                 "waiting_on_sibling",
    "exhausted", "blocked_backpressure", "flowing",
    "consumed", "idle_unused",
    "straggler_a", "straggler_b", "straggler_c",
    "mem_issued", "outstanding_stall", "mem_write", "backend_stall",
};

}  // namespace

uint64_t StatsCollector::get_count(const std::string& node, const char* key) const {
  auto it = counts_.find(node);
  if (it == counts_.end()) return 0;
  auto it2 = it->second.find(key);
  return it2 == it->second.end() ? 0 : it2->second;
}

const StatsCollector::Gauge* StatsCollector::get_gauge(const std::string& node,
                                                        const char* key) const {
  auto it = gauges_.find(node);
  if (it == gauges_.end()) return nullptr;
  auto it2 = it->second.find(key);
  return it2 == it->second.end() ? nullptr : &it2->second;
}

void StatsCollector::log_cycle(uint64_t cycle, Graph& g) {
  for (auto& np : g.nodes) {
    current_node_ = np->name();
    np->collect_stats(*this);
  }
  for (SinkNode* s : g.sinks) {
    if (!first_arrival_.count(s->name()) && s->would_fire()) {
      // +1: this cycle's settled Phase A/B state delivers on the commit
      // that follows, at which point the global cycle counter (whose
      // units this must match -- see SimStats.cycles / the "cycles="
      // printed per sink) has advanced to cycle+1.
      first_arrival_[s->name()] = cycle + 1;
    }
  }
}

void StatsCollector::tally(const char* counter_name) { counts_[current_node_][counter_name]++; }

void StatsCollector::sample(const char* gauge_name, double value) {
  gauges_[current_node_][gauge_name].add(value);
}

void StatsCollector::print_summary(std::ostream& out, Graph& g, uint64_t total_cycles) const {
  out << "=== Simulation Statistics ===\n";

  // --- Node counts -----------------------------------------------------
  std::map<Kind, int> kind_counts;
  std::map<std::string, int> alu_op_counts;
  for (auto& np : g.nodes) {
    Kind k = classify(np.get());
    kind_counts[k]++;
    if (k == Kind::Alu) {
      const OpInfo* info = find_op_info(static_cast<AluNode*>(np.get())->op());
      alu_op_counts[info ? info->mnemonic : "?"]++;
    }
  }
  out << "Node counts:\n";
  for (auto& [k, count] : kind_counts) {
    if (k == Kind::Alu) {
      out << "  alu (" << count << " total):\n";
      for (auto& [mnemonic, n] : alu_op_counts) out << "    " << mnemonic << ": " << n << "\n";
    } else {
      out << "  " << kind_name(k) << ": " << count << "\n";
    }
  }
  out << "  TOTAL: " << g.nodes.size() << "\n\n";

  // --- Cycles to drain -----------------------------------------------------
  out << "Cycles to drain (or reached at deadlock/timeout): " << total_cycles << "\n\n";

  // --- Pipeline latency per output ------------------------------------------
  out << "Pipeline latency (cycles until first token on each output):\n";
  for (SinkNode* s : g.sinks) {
    auto it = first_arrival_.find(s->name());
    out << "  " << s->name() << " (file=" << s->file_path() << "): ";
    if (it != first_arrival_.end()) {
      out << it->second << " cycles\n";
    } else {
      out << "never received a token\n";
    }
  }
  out << "\n";

  // --- Functional-unit utilization ------------------------------------------
  out << "Functional-unit utilization (% of cycles firing new work):\n";
  {
    std::map<std::string, std::vector<double>> util_by_op;
    for (auto& np : g.nodes) {
      auto* alu = dynamic_cast<AluNode*>(np.get());
      if (!alu) continue;
      const OpInfo* info = find_op_info(alu->op());
      util_by_op[info ? info->mnemonic : "?"].push_back(
          pct(get_count(alu->name(), "firing"), total_cycles));
    }
    if (util_by_op.empty()) out << "  (no ALU nodes)\n";
    for (auto& [mnemonic, pcts] : util_by_op) {
      double sum = 0, mn = pcts.front(), mx = pcts.front();
      for (double p : pcts) {
        sum += p;
        mn = std::min(mn, p);
        mx = std::max(mx, p);
      }
      out << "  " << mnemonic << " (" << pcts.size() << " unit" << (pcts.size() == 1 ? "" : "s")
          << "): avg " << std::fixed << std::setprecision(1) << (sum / pcts.size()) << "% (min "
          << mn << "%, max " << mx << "%)\n";
    }
  }
  out << "\n";

  // --- Buffer/register occupancy, grouped by depth --------------------------
  out << "Buffer/register occupancy (grouped by depth):\n";
  {
    std::map<int, std::vector<std::string>> by_depth;
    for (auto& np : g.nodes) {
      auto* buf = dynamic_cast<BufferNode*>(np.get());
      if (buf) by_depth[buf->depth()].push_back(buf->name());
    }
    if (by_depth.empty()) out << "  (no buffer/register nodes)\n";
    for (auto& [depth, names] : by_depth) {
      double occ_sum = 0, occ_peak = 0;
      uint64_t empty_sum = 0, full_sum = 0;
      for (auto& name : names) {
        const Gauge* occ = get_gauge(name, "occupancy");
        if (occ) {
          occ_sum += occ->avg();
          occ_peak = std::max(occ_peak, occ->max);
        }
        empty_sum += get_count(name, "empty");
        full_sum += get_count(name, "full");
      }
      uint64_t total_samples = names.size() * total_cycles;
      out << "  depth=" << depth << " (" << names.size() << " instance"
          << (names.size() == 1 ? "" : "s") << "): avg occupancy " << std::fixed
          << std::setprecision(2) << (names.empty() ? 0.0 : occ_sum / names.size()) << "/"
          << depth << ", peak " << occ_peak << ", " << std::setprecision(1)
          << pct(empty_sum, total_samples) << "% empty, " << pct(full_sum, total_samples)
          << "% full\n";
    }
  }
  out << "\n";

  // --- Memory-mapped IO (mem_load/mem_store) ---------------------------------
  // outstanding_occupancy isn't a kCountCols/CSV column (see
  // counter_applies/write_csv) -- this text summary and the raw
  // get_gauge() API are the only ways to see it, deliberately avoiding
  // widening the --stats-out CSV schema for this one gauge.
  {
    std::vector<std::string> loads, stores;
    for (auto& np : g.nodes) {
      Kind k = classify(np.get());
      if (k == Kind::MemLoad) loads.push_back(np->name());
      if (k == Kind::MemStore) stores.push_back(np->name());
    }
    if (!loads.empty() || !stores.empty()) {
      out << "Memory-mapped IO:\n";
      for (auto& name : loads) {
        uint64_t issued = get_count(name, "mem_issued");
        uint64_t stalled = get_count(name, "outstanding_stall");
        uint64_t backend_stalled = get_count(name, "backend_stall");
        const Gauge* occ = get_gauge(name, "outstanding_occupancy");
        out << "  " << name << " (load): " << issued << " issued, " << std::fixed
            << std::setprecision(1) << pct(stalled, total_cycles) << "% outstanding-stalled";
        if (backend_stalled) {
          out << ", " << pct(backend_stalled, total_cycles) << "% backend-stalled (DRAM/backend "
                 "contention, not the local outstanding-request limit)";
        }
        if (occ) {
          out << ", avg outstanding " << std::setprecision(2) << occ->avg() << ", peak "
              << occ->max;
        }
        out << "\n";
      }
      for (auto& name : stores) {
        uint64_t backend_stalled = get_count(name, "backend_stall");
        out << "  " << name << " (store): " << get_count(name, "mem_write") << " write(s)";
        if (backend_stalled) {
          out << ", " << std::fixed << std::setprecision(1) << pct(backend_stalled, total_cycles)
              << "% backend-stalled";
        }
        out << "\n";
      }
    }
  }
  out << "\n";

  // --- Fork branch synchronization -------------------------------------------
  out << "Fork branch synchronization:\n";
  {
    std::vector<std::pair<double, std::string>> waits;
    for (auto& np : g.nodes) {
      if (!dynamic_cast<ForkNode*>(np.get())) continue;
      waits.push_back({pct(get_count(np->name(), "waiting_on_sibling"), total_cycles), np->name()});
    }
    if (waits.empty()) {
      out << "  (no fork nodes)\n";
    } else {
      double sum = 0;
      for (auto& [p, n] : waits) sum += p;
      out << "  " << waits.size() << " fork(s), avg " << std::fixed << std::setprecision(1)
          << (sum / waits.size()) << "% of cycles waiting on a slower sibling branch\n";
      std::sort(waits.begin(), waits.end(), std::greater<>());
      if (waits.front().first > 0.0) {
        out << "  worst offenders:\n";
        for (size_t i = 0; i < std::min<size_t>(5, waits.size()) && waits[i].first > 0.0; ++i) {
          out << "    " << waits[i].second << ": " << waits[i].first << "%\n";
        }
      }
    }
  }
  out << "\n";

  // --- Reconvergent-path imbalance (static lower bound + this run's -------
  // --- observed straggler ports) -----------------------------------------
  out << "Reconvergent-path imbalance (static lower bound; see README):\n";
  {
    std::vector<JoinImbalance> joins = analyze_reconvergence(g);
    int resolved = 0;
    for (auto& j : joins) {
      if (j.has_reconvergence) resolved++;
    }
    if (joins.empty()) {
      out << "  (no joins -- every ALU here is unary)\n";
    } else {
      out << "  " << joins.size() << " join(s) (arity>=2 ALUs) analyzed, " << resolved
          << " found a fork shared by 2+ operands\n";
      std::sort(joins.begin(), joins.end(), [](const JoinImbalance& a, const JoinImbalance& b) {
        auto imbalance = [](const JoinImbalance& j) {
          if (!j.has_reconvergence || j.branch_cost.empty()) return -1;
          return *std::max_element(j.branch_cost.begin(), j.branch_cost.end()) -
                 *std::min_element(j.branch_cost.begin(), j.branch_cost.end());
        };
        return imbalance(a) > imbalance(b);
      });
      // Collect the formatted lines *before* deciding what header to print:
      // a join resolving to a fork but with equal costs on every member
      // port (imbalance 0 -- perfectly balanced routing, not an
      // "offender") is a real and useful thing to say explicitly, not
      // something to silently filter into an unexplained empty section.
      static const char* const kPortLabel[] = {"a", "b", "c"};
      static const char* const kStragglerKey[] = {"straggler_a", "straggler_b", "straggler_c"};
      std::vector<std::string> offender_lines;
      int balanced_count = 0;
      for (auto& j : joins) {
        if (!j.has_reconvergence) continue;
        int imbalance = *std::max_element(j.branch_cost.begin(), j.branch_cost.end()) -
                         *std::min_element(j.branch_cost.begin(), j.branch_cost.end());
        if (imbalance == 0) {
          balanced_count++;
          continue;
        }
        if (offender_lines.size() >= 5) continue;
        std::ostringstream line;
        line << std::fixed << std::setprecision(1);
        line << "    " << j.join->name() << ": fork " << j.fork->name() << ", costs [";
        for (size_t k = 0; k < j.member_ports.size(); ++k) {
          if (k) line << ", ";
          line << kPortLabel[j.member_ports[k]] << "=" << j.branch_cost[k];
        }
        line << "], imbalance " << imbalance << " cycle" << (imbalance == 1 ? "" : "s")
             << " -- observed straggler: ";
        for (size_t k = 0; k < j.member_ports.size(); ++k) {
          if (k) line << ", ";
          int port = j.member_ports[k];
          line << kPortLabel[port] << " "
               << pct(get_count(j.join->name(), kStragglerKey[port]), total_cycles) << "%";
        }
        if (!j.note.empty()) line << " (" << j.note << ")";
        offender_lines.push_back(line.str());
      }
      if (!offender_lines.empty()) {
        out << "  worst offenders (static branch costs, this run's observed straggler %):\n";
        for (auto& line : offender_lines) out << line << "\n";
        if (balanced_count > 0) {
          out << "  (" << balanced_count << " more resolved join(s) are perfectly balanced, "
              << "imbalance 0 -- not shown above)\n";
        }
      } else if (resolved > 0) {
        out << "  all " << resolved << " resolved join(s) are perfectly balanced (imbalance 0)\n";
      }
    }
  }
  out << "\n";

  // --- Pipelining efficiency (approximate) ------------------------------------
  {
    size_t ideal = 0;
    for (SourceNode* s : g.sources) ideal = std::max(ideal, s->total_values());
    if (ideal > 0 && total_cycles > 0) {
      out << "Pipelining efficiency (approximate, throughput-only baseline):\n"
          << "  ideal (longest input stream) = " << ideal << " cycles, actual = " << total_cycles
          << " cycles (" << std::fixed << std::setprecision(1) << pct(ideal, total_cycles)
          << "%)\n"
          << "  NOTE: ignores fixed pipeline fill/drain latency -- a rough guide, not an exact "
             "bound.\n\n";
    }
  }

  // --- Likely bottleneck -------------------------------------------------------
  {
    static constexpr const char* kStallStats[] = {
        "backpressured", "starved_all", "starved_partial",
        "waiting_on_sibling", "stalled", "blocked_backpressure"};
    std::string worst_name;
    const char* worst_stat = nullptr;
    double worst_pct = -1.0;
    for (auto& np : g.nodes) {
      for (const char* stat : kStallStats) {
        uint64_t c = get_count(np->name(), stat);
        if (c == 0) continue;
        double p = pct(c, total_cycles);
        if (p > worst_pct) {
          worst_pct = p;
          worst_name = np->name();
          worst_stat = stat;
        }
      }
    }
    if (worst_stat) {
      out << "Likely bottleneck: " << worst_name << " (" << std::fixed << std::setprecision(1)
          << worst_pct << "% \"" << worst_stat << "\")\n";
    }
  }

  // --- Memory regions with a shared timing model ----------------------------
  {
    std::map<std::string, const IMemoryTimingModel*> shared;  // sorted for stable output
    for (auto& [name, region] : g.mem_regions)
      if (region->shared_timing()) shared.emplace(name, region->shared_timing());
    for (auto& [name, model] : shared) {
      std::ostringstream line;
      model->describe(line);
      if (!line.str().empty()) out << "Memory region " << name << ": " << line.str() << "\n";
    }
  }
  {
    std::map<std::string, const Graph::MemCache*> caches;  // sorted for stable output
    for (auto& [name, cache] : g.mem_caches) caches.emplace(name, &cache);
    for (auto& [name, cache] : caches) {
      std::ostringstream line;
      cache->model->describe(line);
      out << "Memory cache " << name << " (region " << cache->region << "): " << line.str() << "\n";
    }
  }
}

void StatsCollector::write_csv(const std::string& path, Graph& g) const {
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out) throw LoadError("--stats-out: cannot open '" + path + "' for writing");

  std::unordered_map<AluNode*, const JoinImbalance*> recon_by_join;
  std::vector<JoinImbalance> joins = analyze_reconvergence(g);
  for (auto& j : joins) recon_by_join[j.join] = &j;

  out << "name,kind,op,depth";
  for (const char* c : kCountCols) out << "," << c;
  out << ",occupancy_min,occupancy_max,occupancy_avg,occupancy_samples"
      << ",recon_fork,recon_cost_a,recon_cost_b,recon_cost_c,recon_imbalance\n";

  for (auto& np : g.nodes) {
    Kind k = classify(np.get());
    out << np->name() << "," << kind_name(k) << ",";
    if (k == Kind::Alu) {
      const OpInfo* info = find_op_info(static_cast<AluNode*>(np.get())->op());
      out << (info ? info->mnemonic : "?");
    }
    out << ",";
    if (k == Kind::Buffer) out << static_cast<BufferNode*>(np.get())->depth();

    for (const char* c : kCountCols) {
      out << ",";
      if (counter_applies(k, c)) out << get_count(np->name(), c);
    }

    if (k == Kind::Buffer) {
      const Gauge* occ = get_gauge(np->name(), "occupancy");
      if (occ) {
        out << "," << occ->min << "," << occ->max << "," << occ->avg() << "," << occ->n;
      } else {
        out << ",,,,";
      }
    } else {
      out << ",,,,";
    }

    out << ",";
    auto it = recon_by_join.find(k == Kind::Alu ? static_cast<AluNode*>(np.get()) : nullptr);
    if (it != recon_by_join.end() && it->second->has_reconvergence) {
      const JoinImbalance& j = *it->second;
      out << j.fork->name();
      // recon_cost_a/b/c indexed by actual operand port, not by position
      // in member_ports -- a port excluded from the group (e.g. ffma's c
      // in the common x*x+c shape) stays blank, not misaligned into a's
      // or b's column.
      for (int port = 0; port < 3; ++port) {
        out << ",";
        auto pos = std::find(j.member_ports.begin(), j.member_ports.end(), port);
        if (pos != j.member_ports.end()) {
          out << j.branch_cost[pos - j.member_ports.begin()];
        }
      }
      out << "," << (*std::max_element(j.branch_cost.begin(), j.branch_cost.end()) -
                      *std::min_element(j.branch_cost.begin(), j.branch_cost.end()));
    } else {
      out << ",,,,";
    }
    out << "\n";
  }
}
