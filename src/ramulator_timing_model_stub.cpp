// Compiled only in the default build (WITH_RAMULATOR unset) -- see
// ramulator_timing_model.h and the Makefile's WITH_RAMULATOR gating. The
// real implementation, built only under WITH_RAMULATOR=1, lives in the
// sibling ramulator_timing_model.cpp (never both compiled at once).
#include "ramulator_timing_model.h"

#include "errors.h"

std::unique_ptr<IMemoryTimingModel> make_ramulator_timing_model(const RamulatorTimingConfig& cfg) {
  throw LoadError("region '" + cfg.region_name +
                   "': timing=ramulator requires dfsim to be built with WITH_RAMULATOR=1 "
                   "(rebuild via 'make WITH_RAMULATOR=1'); this binary was built without "
                   "Ramulator support");
}
