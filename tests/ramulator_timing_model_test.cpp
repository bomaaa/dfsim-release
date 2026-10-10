// Standalone unit test for RamulatorTimingModel (src/ramulator_timing_model.cpp),
// driven directly against a real libramulator.so and the checked-in
// configs/ramulator_ddr4.yaml -- NOT built or run by `make test`. Only
// runs via `make WITH_RAMULATOR=1 test-ramulator` (tests/run_ramulator_tests.sh),
// which skips gracefully if WITH_RAMULATOR wasn't requested or
// thirdparty/ramulator2/libramulator.so is missing. Must be run from the
// repo root (configs/ramulator_ddr4.yaml
// is a relative path).
//
// Covers: a basic issue -> async completion round trip against the real
// backend, and real backend backpressure (hammer try_issue_read until it
// returns false, then confirm a later retry of the identical address
// succeeds once the backend has room again). MemLoadNode's own
// out-of-order-delivery re-sequencing is tested independently of any
// particular backend in tests/mem_node_test.cpp (always run) -- see that
// file's OutOfOrderTimingModel.
#include <cassert>
#include <cstdio>
#include <cstdlib>

#include "../src/ramulator_timing_model.h"

namespace {
int checks = 0;
void check(bool cond, const char* msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg);
    std::abort();
  }
}
}  // namespace

void test_basic_round_trip() {
  RamulatorTimingConfig cfg{"R0", "configs/ramulator_ddr4.yaml", 1.0};
  auto model = make_ramulator_timing_model(cfg);

  bool completed = false;
  bool accepted = false;
  for (uint64_t cyc = 0; cyc < 2000 && !completed; cyc++) {
    model->tick(cyc);
    if (cyc == 0) {
      accepted = model->try_issue_read(0x1000, [&] { completed = true; });
    }
  }
  check(accepted, "basic round trip: issue is accepted (backend has room)");
  check(completed, "basic round trip: read completes within 2000 cycles");
}

void test_write_is_posted_and_accepted() {
  RamulatorTimingConfig cfg{"R0", "configs/ramulator_ddr4.yaml", 1.0};
  auto model = make_ramulator_timing_model(cfg);
  model->tick(0);
  check(model->try_issue_write(0x2000), "write: accepted immediately (backend has room)");
}

void test_backpressure_then_retry_succeeds() {
  RamulatorTimingConfig cfg{"R0", "configs/ramulator_ddr4.yaml", 1.0};
  auto model = make_ramulator_timing_model(cfg);

  int accepted_count = 0;
  bool saw_rejection = false;
  uint64_t cyc = 0;
  model->tick(cyc);
  // Hammer the same cycle's queue with reads to different addresses
  // (spread across rows so the scheduler can't just coalesce them) until
  // the real backend's own queue depth finally says no -- real
  // backpressure, not a hand-rolled placeholder.
  for (uint32_t i = 0; i < 4096; i++) {
    bool ok = model->try_issue_read(i * 0x1000, [] {});
    if (ok) {
      accepted_count++;
    } else {
      saw_rejection = true;
      break;
    }
  }
  check(saw_rejection, "backpressure: the real backend's queue eventually says no");
  check(accepted_count > 0, "backpressure: at least some requests were accepted first");

  // Drain by ticking far ahead, then retry the SAME address that was
  // just rejected -- must succeed once the backend has room again.
  for (uint64_t c = cyc + 1; c < cyc + 5000; c++) model->tick(c);
  bool retry_ok = model->try_issue_read(accepted_count * 0x1000, [] {});
  check(retry_ok, "backpressure: retrying the identical address later succeeds");
}

int main() {
  test_basic_round_trip();
  test_write_is_posted_and_accepted();
  test_backpressure_then_retry_succeeds();
  std::printf("RamulatorTimingModel unit test: %d checks passed\n", checks);
  return 0;
}
