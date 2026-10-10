#include "trace_csv.h"

#include <iomanip>

#include "errors.h"

CsvTraceSink::CsvTraceSink(const std::string& path) {
  out_.open(path, std::ios::out | std::ios::trunc);
  if (!out_) throw LoadError("cannot open trace file '" + path + "' for writing");
  out_ << "cycle,node,direction,port,valid,ready,data\n";
}

void CsvTraceSink::log_row(uint64_t cycle, const std::string& node, const char* direction,
                            const std::string& port, const Channel& ch) {
  out_ << cycle << "," << node << "," << direction << "," << port << "," << (ch.valid ? 1 : 0)
       << "," << (ch.ready ? 1 : 0) << "," << std::hex << std::setw(8) << std::setfill('0')
       << ch.data << std::dec << "\n";
}

void CsvTraceSink::log_cycle(uint64_t cycle, Graph& g) {
  for (auto& np : g.nodes) {
    Node* n = np.get();
    auto& outs = n->outputs_mut();
    for (size_t i = 0; i < outs.size(); ++i) {
      log_row(cycle, n->name(), "out", std::to_string(i), outs[i]);
    }
    // Deliberately re-traces each input Channel a second time (it's already
    // covered once above, under its producer's own "out" row) -- see
    // Node::input_ports' comment (node.h) for why: it groups a multi-operand
    // consumer's (or a sink's) view of its own inputs under its own name.
    for (auto& [label, ch] : n->input_ports()) {
      log_row(cycle, n->name(), "in", label, *ch);
    }
  }
}
