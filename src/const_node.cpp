#include "const_node.h"

#include "stats.h"

void ConstNode::collect_stats(StatsRecorder& rec) const {
  // valid_out is always true (see the class comment), so "consumed" vs
  // "idle_unused" -- keyed on whether the consumer actually took it this
  // cycle -- flags a constant nothing ever reads (dead logic) versus one
  // that's genuinely in active use.
  rec.tally(outputs_[0].ready ? "consumed" : "idle_unused");
}
