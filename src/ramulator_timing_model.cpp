// Compiled only under WITH_RAMULATOR=1 -- the default build instead
// compiles ramulator_timing_model_stub.cpp (never both compiled at once;
// see the Makefile's WITH_RAMULATOR gating and ramulator_timing_model.h).
#include "ramulator_timing_model.h"

#include <cmath>
#include <stdexcept>
#include <utility>

#include "errors.h"
#include "ramulator/base/config.h"
#include "ramulator/base/factory.h"
#include "ramulator/base/request.h"
#include "ramulator/frontend/i_frontend.h"
#include "ramulator/memory_system/i_memory_system.h"

namespace {

// Drives one Ramulator2 (External frontend + DRAM memory system) pair,
// confirmed end-to-end against a real exported config before this class
// was written (see the memory timing model plan): receive_external_
// requests returns false on real backend backpressure; a successful
// read's callback fires asynchronously, from inside a LATER tick() call,
// never synchronously; writes are posted (no completion callback is ever
// registered for one -- controller_base.cpp guards every callback
// invocation with `if (req.callback) ...`, so an empty std::function here
// is safe).
class RamulatorTimingModel : public IMemoryTimingModel {
 public:
  explicit RamulatorTimingModel(const RamulatorTimingConfig& cfg) {
    Ramulator::ConfigNode config;
    try {
      config = Ramulator::Config::parse_config_file(cfg.yaml_path);
    } catch (const std::exception& e) {
      throw LoadError("region '" + cfg.region_name + "': failed to load Ramulator config '" +
                       cfg.yaml_path + "': " + e.what() +
                       " (expected YAML produced by 'python3 -m ramulator export "
                       "<script>.py -o " + cfg.yaml_path + "')");
    }

    frontend_ = Ramulator::Factory::create_frontend(config);
    memsys_ = Ramulator::Factory::create_memory_system(config);
    frontend_->connect_memory_system(memsys_);
    memsys_->connect_frontend(frontend_);

    double tck_ns = memsys_->get_tCK();
    clock_ps_ = llround(cfg.clock_ns * 1000.0);
    tck_ps_ = llround(static_cast<double>(tck_ns) * 1000.0);
    if (clock_ps_ <= 0 || tck_ps_ <= 0) {
      throw LoadError("region '" + cfg.region_name + "': invalid clock_ns=" +
                       std::to_string(cfg.clock_ns) +
                       " or Ramulator-reported tCK=" + std::to_string(tck_ns) +
                       "ns -- both must be positive");
    }
  }

  ~RamulatorTimingModel() override {
    // Mirrors thirdparty/ramulator2/resources/gem5_wrappers/ramulator2_base.cc's own
    // teardown exactly -- Factory::create_frontend/create_memory_system
    // return ownership to the caller as plain pointers; there is no
    // separate destroy/release API.
    delete frontend_;
    delete memsys_;
  }

  void tick(uint64_t dfsim_cycle) override {
    if (have_ticked_ && dfsim_cycle == last_ticked_cycle_) return;  // idempotent per cycle
    have_ticked_ = true;
    last_ticked_cycle_ = dfsim_cycle;
    // Integer-picosecond Bresenham-style accumulator: converts dfsim's
    // (possibly non-integer-ratio) clock_ns into the correct number of
    // Ramulator mem->tick() calls for this one dfsim cycle, with zero
    // long-run drift.
    accumulator_ps_ += clock_ps_;
    while (accumulator_ps_ >= tck_ps_) {
      memsys_->tick();
      accumulator_ps_ -= tck_ps_;
    }
  }

  bool try_issue_read(uint32_t addr, std::function<void()> on_complete) override {
    auto cb = [on_complete = std::move(on_complete)](Ramulator::Request&) { on_complete(); };
    return frontend_->receive_external_requests(Ramulator::Request::Type::Read,
                                                 static_cast<Ramulator::Addr_t>(addr),
                                                 /*source_id=*/0, std::move(cb),
                                                 /*size_bytes=*/4);
  }

  bool try_issue_write(uint32_t addr) override {
    // No callback at all -- posted write, see the class comment above.
    return frontend_->receive_external_requests(
        Ramulator::Request::Type::Write, static_cast<Ramulator::Addr_t>(addr),
        /*source_id=*/0, std::function<void(Ramulator::Request&)>{}, /*size_bytes=*/4);
  }

 private:
  Ramulator::IFrontEnd* frontend_ = nullptr;
  Ramulator::IMemorySystem* memsys_ = nullptr;
  int64_t clock_ps_ = 0;
  int64_t tck_ps_ = 0;
  int64_t accumulator_ps_ = 0;
  uint64_t last_ticked_cycle_ = 0;
  bool have_ticked_ = false;
};

}  // namespace

std::unique_ptr<IMemoryTimingModel> make_ramulator_timing_model(const RamulatorTimingConfig& cfg) {
  return std::make_unique<RamulatorTimingModel>(cfg);
}
