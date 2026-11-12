// Standalone unit test for the DfsimPower controller plugin
// (src/ramulator_power_plugin.cpp) through RamulatorTimingModel's
// describe() line, against the checked-in DDR4/HBM3 configs. Like
// ramulator_timing_model_test.cpp: only run by `make WITH_RAMULATOR=1
// test-ramulator`, from the repo root.
//
// Covers: activations/precharges from row hits vs row conflicts (open-row
// policy), reads and writes counted per burst, active + idle cycles adding
// up to the simulated cycles per domain, all-bank refresh at the nREFI
// rate on an idle device, one line summed over 4 channels, and HBM3's
// pseudo channels as power domains with per-bank refresh.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "../src/ramulator_timing_model.h"

namespace {
int checks = 0;
void check(bool cond, const std::string& msg) {
  checks++;
  if (!cond) {
    std::fprintf(stderr, "FAILED: %s\n", msg.c_str());
    std::abort();
  }
}

// key=value fields of the "dram power (...)" part of describe().
std::map<std::string, long long> power_fields(const IMemoryTimingModel& m) {
  std::ostringstream o;
  m.describe(o);
  const std::string s = o.str();
  const auto at = s.find("dram power (");
  check(at != std::string::npos, "describe() has a dram power part: " + s);
  std::map<std::string, long long> f;
  std::istringstream in(s.substr(s.find(')', at) + 2));
  std::string tok;
  while (in >> tok) {
    const auto eq = tok.find('=');
    if (eq != std::string::npos) f[tok.substr(0, eq)] = std::stoll(tok.substr(eq + 1));
  }
  return f;
}

// Issues reads to `addrs` one at a time (each after the previous completed),
// then idles until `end` dfsim cycles.
void serial_reads(IMemoryTimingModel& m, const std::vector<uint32_t>& addrs, uint64_t end) {
  size_t next = 0;
  bool busy = false;
  for (uint64_t cyc = 0; cyc < end; cyc++) {
    m.tick(cyc);
    if (!busy && next < addrs.size()) {
      if (m.try_issue_read(addrs[next], [&] { busy = false; })) {
        busy = true;
        next++;
      }
    }
  }
  check(next == addrs.size() && !busy, "all serial reads completed");
}
}  // namespace

void test_row_hits_and_conflicts() {
  {
    auto m = make_ramulator_timing_model({"R0", "configs/ramulator_ddr4.yaml", 1.0});
    serial_reads(*m, std::vector<uint32_t>(8, 0x1000), 2000);
    auto f = power_fields(*m);
    check(f["act"] == 1 && f["pre"] == 0, "row hits: one activation, no precharge (open row)");
    check(f["rd"] == 8 && f["wr"] == 0, "row hits: 8 read bursts");
    check(f["domains"] == 1 && f["channels"] == 1, "DDR4, 1 rank: one domain");
    check(f["active"] + f["idle"] == f["cycles"], "active + idle = cycles");
  }
  {
    std::vector<uint32_t> addrs;
    for (uint32_t i = 0; i < 8; i++) addrs.push_back(0x1000 + i * 0x100000);  // same bank, new row each time
    auto m = make_ramulator_timing_model({"R0", "configs/ramulator_ddr4.yaml", 1.0});
    serial_reads(*m, addrs, 4000);
    auto f = power_fields(*m);
    check(f["act"] == 8 && f["pre"] == 7, "row conflicts: 8 activations, 7 precharges");
    check(f["idle"] >= 7 * f["t.nRP"], "row conflicts: precharged at least nRP per conflict");
  }
}

void test_writes_counted() {
  auto m = make_ramulator_timing_model({"R0", "configs/ramulator_ddr4.yaml", 1.0});
  int accepted = 0;
  for (uint64_t cyc = 0; cyc < 5000; cyc++) {
    m->tick(cyc);
    if (accepted < 16 && m->try_issue_write(0x4000 + accepted * 64)) accepted++;
  }
  auto f = power_fields(*m);
  check(accepted == 16 && f["wr"] == 16, "16 posted writes, 16 write bursts");
}

void test_refresh_on_idle_device() {
  auto m = make_ramulator_timing_model({"R0", "configs/ramulator_ddr4.yaml", 1.0});
  for (uint64_t cyc = 0; cyc < 200000; cyc++) m->tick(cyc);
  auto f = power_fields(*m);
  const long long expected = f["cycles"] / 9363;  // DDR4_2400R nREFI (configs/ramulator_ddr4.yaml)
  check(f["ref.REFab"] >= expected - 1 && f["ref.REFab"] <= expected + 1, "idle: REFab every nREFI");
  check(f["act"] == 0 && f["rd"] == 0, "idle: no activations or reads");
  const long long busy = f["ref.REFab"] * f["t.nRFC"];
  check(f["active"] >= busy - f["t.nRFC"] && f["active"] <= busy, "idle: active only while refreshing");
  check(f["active"] + f["idle"] == f["cycles"], "idle: active + idle = cycles");
}

void test_four_channels_summed() {
  auto m = make_ramulator_timing_model({"R0", "configs/ramulator_ddr4_ch4.yaml", 1.0});
  std::vector<uint32_t> addrs;
  for (uint32_t i = 0; i < 4; i++) addrs.push_back(i * 64);  // consecutive lines: one per channel
  serial_reads(*m, addrs, 2000);
  auto f = power_fields(*m);
  check(f["channels"] == 4 && f["domains"] == 4, "4 channels, one rank each");
  check(f["act"] == 4 && f["rd"] == 4, "one activation and read per channel");
  check(f["active"] + f["idle"] == 4 * f["cycles"], "active + idle = cycles x domains");
}

void test_hbm3_pseudo_channels() {
  auto m = make_ramulator_timing_model({"R0", "configs/ramulator_hbm3_mop4clxor.yaml", 1.0});
  for (uint64_t cyc = 0; cyc < 50000; cyc++) m->tick(cyc);
  auto f = power_fields(*m);
  check(f["domains"] == 2, "HBM3: two pseudo channels per channel");
  check(f["ref.REFpb"] > 0, "HBM3: per-bank refresh counted");
  check(f["active"] + f["idle"] == 2 * f["cycles"], "HBM3: active + idle = cycles x domains");
}

int main() {
  test_row_hits_and_conflicts();
  test_writes_counted();
  test_refresh_on_idle_device();
  test_four_channels_summed();
  test_hbm3_pseudo_channels();
  std::printf("ramulator_power_test: %d checks passed\n", checks);
  return 0;
}
