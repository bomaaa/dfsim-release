#pragma once
#include <cstdint>
#include <ostream>
#include <string>
#include <unordered_map>

#include "graph.h"
#include "trace.h"

// Fed to Node::collect_stats() (node.h) once per cycle, per node, only when
// --stats/--stats-out is active. `tally` increments a named per-node
// counter by 1 (e.g. "firing", "backpressured" -- see the per-node-type
// comments in alu_node.cpp/buffer_node.cpp/fork_node.cpp/source_node.cpp/
// const_node.h for the exact counters each type reports); `sample` records
// a numeric observation under a named per-node gauge (min/max/sum/count
// tracked automatically, e.g. buffer occupancy), for reporting
// peak/average later.
class StatsRecorder {
 public:
  virtual ~StatsRecorder() = default;
  virtual void tally(const char* counter_name) = 0;
  virtual void sample(const char* gauge_name, double value) = 0;
};

// --stats / --stats-out: collects per-cycle activity for every node (via
// the Node::collect_stats callback) plus per-sink pipeline latency, then
// reports a human-readable summary (print_summary) and/or a detailed
// per-node CSV (write_csv). Implements TraceObserver so it slots into
// main.cpp's existing observer list exactly like CsvTraceSink/
// VcdTraceSink -- Simulator itself needs no changes at all, and this
// class is simply never constructed unless a stats flag is passed, so
// there is no cost when it isn't requested.
class StatsCollector : public TraceObserver, public StatsRecorder {
 public:
  void log_cycle(uint64_t cycle, Graph& g) override;

  void tally(const char* counter_name) override;
  void sample(const char* gauge_name, double value) override;

  // total_cycles: the final SimStats.cycles from the run (drain count, or
  // the cycle reached at a deadlock/livelock timeout).
  void print_summary(std::ostream& out, Graph& g, uint64_t total_cycles) const;

  // Throws LoadError if `path` can't be opened for writing.
  void write_csv(const std::string& path, Graph& g) const;

 private:
  struct Gauge {
    double min = 0, max = 0, sum = 0;
    uint64_t n = 0;
    bool has_value = false;
    void add(double v) {
      if (!has_value || v < min) min = v;
      if (!has_value || v > max) max = v;
      sum += v;
      n++;
      has_value = true;
    }
    double avg() const { return n ? sum / static_cast<double>(n) : 0.0; }
  };

  uint64_t get_count(const std::string& node, const char* key) const;
  const Gauge* get_gauge(const std::string& node, const char* key) const;

  std::unordered_map<std::string, std::unordered_map<std::string, uint64_t>> counts_;
  std::unordered_map<std::string, std::unordered_map<std::string, Gauge>> gauges_;
  std::unordered_map<std::string, uint64_t> first_arrival_;  // sink name -> cycle
  std::string current_node_;  // set by log_cycle before each collect_stats() call
};
