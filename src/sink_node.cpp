#include "sink_node.h"

#include <iomanip>
#include <sstream>

#include "errors.h"

SinkNode::SinkNode(std::string name, std::string file_path, int expect_count, RateConfig rate)
    : Node(std::move(name)),
      file_path_(std::move(file_path)),
      expect_count_(expect_count),
      gate_(rate) {
  // Opening (truncating) here at load time both creates the output file and
  // fails fast if the directory isn't writable (§6.1), rather than
  // discovering it after cycle 10,000.
  file_.open(file_path_, std::ios::out | std::ios::trunc);
  if (!file_) {
    throw LoadError("sink '" + name_ + "': cannot open output file '" + file_path_ +
                     "' for writing");
  }
}

bool SinkNode::propagate_ready() {
  bool old = in_->ready;
  in_->ready = gate_.active();
  return old != in_->ready;
}

void SinkNode::commit(uint64_t /*cycle*/) {
  bool fired_in = in_->valid && in_->ready;
  if (fired_in) {
    std::ostringstream oss;
    oss << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << in_->data;
    file_ << oss.str() << "\n";
    file_.flush();  // partial run's output must stay inspectable
    received_++;
  }
}
