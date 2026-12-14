#pragma once
#include <optional>

#include "elastic_fifo.h"
#include "node.h"

// type=buffer, §3/§4.1. depth=1 IS an ER; this is just the ElasticFifo
// primitive wrapped as a standalone one-in/one-out Node.
//
// `initial`, if set, pre-seeds the buffer as already-occupied (see
// elastic_fifo.h) via the DOT attribute `initial=<8 hex digits>` -- a
// spec extension needed to bootstrap a feedback loop (§9.5).
class BufferNode : public Node {
 public:
  BufferNode(std::string name, int depth, std::optional<uint32_t> initial = std::nullopt,
             FifoImpl impl = FifoImpl::AcceptOnDequeue);

  void propagate_valid() override;
  bool propagate_ready() override;
  void commit(uint64_t cycle) override;
  bool is_stateful() const override { return true; }
  bool has_token() const override { return fifo_.valid_out(); }
  void collect_stats(StatsRecorder& rec) const override;
  std::vector<std::pair<std::string, const Channel*>> input_ports() const override {
    return {{"in", in_}};
  }

  void set_input(Channel* in) { in_ = in; }

  // Introspection only (--stats' node classification/report labeling).
  int depth() const { return fifo_.depth(); }
  FifoImpl impl() const { return fifo_.impl(); }

 private:
  ElasticFifo fifo_;
  Channel* in_ = nullptr;
};
