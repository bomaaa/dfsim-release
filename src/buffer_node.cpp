#include "buffer_node.h"

#include "stats.h"

BufferNode::BufferNode(std::string name, int depth, std::optional<uint32_t> initial, FifoImpl impl)
    : Node(std::move(name)), fifo_(depth, initial, impl) {
  outputs_.resize(1);
}

void BufferNode::propagate_valid() {
  outputs_[0].valid = fifo_.valid_out();
  if (outputs_[0].valid) outputs_[0].data = fifo_.front();
}

bool BufferNode::propagate_ready() {
  bool r = fifo_.ready_in(outputs_[0].ready);
  bool old = in_->ready;
  in_->ready = r;
  return old != r;
}

void BufferNode::commit(uint64_t /*cycle*/) {
  bool fired_in = in_->valid && in_->ready;
  bool fired_out = outputs_[0].valid && outputs_[0].ready;
  fifo_.commit(fired_in, fired_out, in_->data);
}

void BufferNode::collect_stats(StatsRecorder& rec) const {
  int count = fifo_.count();
  int depth = fifo_.depth();
  if (count == 0) {
    rec.tally("empty");
  } else if (count == depth) {
    rec.tally("full");
  } else {
    rec.tally("partial");
  }
  // Offering data the consumer won't take this cycle -- a real,
  // observable backpressure stall, distinct from just "full" (a full
  // buffer that's also draining this cycle isn't stalled at all).
  if (outputs_[0].valid && !outputs_[0].ready) rec.tally("stalled");
  rec.sample("occupancy", static_cast<double>(count));
}
