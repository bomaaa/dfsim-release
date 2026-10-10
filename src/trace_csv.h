#pragma once
#include <cstdint>
#include <fstream>
#include <string>

#include "graph.h"
#include "node.h"
#include "trace.h"

// --trace: flat per-cycle CSV (cycle,node,direction,port,valid,ready,data).
// Every channel is logged twice: once as its producer's "out" row (indexed
// by output port number, as before), and once more as an "in" row under
// each consumer that reads it (labeled by that consumer's own port name,
// e.g. an AluNode's "in_a"/"in_b"/"in_c") -- see Node::input_ports (node.h).
class CsvTraceSink : public TraceObserver {
 public:
  explicit CsvTraceSink(const std::string& path);
  void log_cycle(uint64_t cycle, Graph& g) override;

 private:
  void log_row(uint64_t cycle, const std::string& node, const char* direction,
               const std::string& port, const Channel& ch);

  std::ofstream out_;
};
