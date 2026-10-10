#include "source_node.h"

#include "stats.h"

SourceNode::SourceNode(std::string name, std::vector<uint32_t> values, RateConfig rate)
    : Node(std::move(name)), values_(std::move(values)), gate_(rate) {
  outputs_.resize(1);
}

void SourceNode::propagate_valid() {
  outputs_[0].valid = fifo_.valid_out() && gate_.active();
  if (outputs_[0].valid) outputs_[0].data = fifo_.front();
}

bool SourceNode::propagate_ready() {
  return false;  // no input channel; nothing to write
}

void SourceNode::commit(uint64_t /*cycle*/) {
  bool fired_out = outputs_[0].valid && outputs_[0].ready;
  bool has_next = cursor_ < values_.size();
  bool fired_in = fifo_.ready_in(outputs_[0].ready) && has_next;
  uint32_t data_in = has_next ? values_[cursor_] : 0;
  fifo_.commit(fired_in, fired_out, data_in);
  if (fired_in) cursor_++;
}

void SourceNode::collect_stats(StatsRecorder& rec) const {
  if (exhausted()) {
    rec.tally("exhausted");
  } else if (!fifo_.valid_out()) {
    rec.tally("idle");  // startup transient: not yet loaded this cycle
  } else if (!outputs_[0].ready) {
    rec.tally("blocked_backpressure");
  } else {
    rec.tally("flowing");
  }
}
