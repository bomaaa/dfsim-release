#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// DRAM power counters for one Ramulator2 controller (one channel), kept by
// the DfsimPower controller plugin (ramulator_power_plugin.cpp) that
// ramulator_timing_model.cpp attaches to every controller of a region's
// memory system. WITH_RAMULATOR=1 builds only; no Ramulator2 headers here.
//
// These are the inputs of a DRAMPower-style energy estimate, which
// scripts/cgraexp/energy.py computes from per-device currents:
//   ACT  (IDD0 - IDD3N) x nRAS   per activation
//   PRE  (IDD0 - IDD2N) x nRP    per bank precharged (PREpb, PREab, auto-precharge)
//   RD   (IDD4R - IDD3N) x nBL   per read burst; WR likewise with IDD4W
//   REF  (IDD5B - IDD3N) x nRFC  per all-bank refresh
//   background IDD3N x active cycles + IDD2N x idle cycles
// summed over every power domain (rank, or pseudo channel for HBM) and
// multiplied by the devices per domain. A domain is active while any of
// its banks is open or a refresh is in progress.
struct DramPowerCounts {
  std::string standard;
  int domains = 0;               // power domains (ranks / pseudo channels) in this channel
  int dq = 0, channel_width = 0, tx_bytes = 0;  // tx_bytes: bytes per read/write burst
  uint64_t cycles = 0;           // DRAM clock cycles simulated (per domain)
  uint64_t active_cycles = 0;    // summed over domains
  uint64_t idle_cycles = 0;      // summed over domains
  uint64_t activations = 0, precharges = 0, reads = 0, writes = 0;
  std::map<std::string, uint64_t> refreshes;  // refresh commands, by command name
  std::map<std::string, int> timing;          // nBL, nRAS, nRP, nRFC*, tCK_ps (those the standard has)
};

// Counters of every controller of the memory system created with `tag`,
// up to the controllers' current cycle (a snapshot; counting continues).
std::vector<DramPowerCounts> dram_power_snapshot(int tag);

// One line, appended to a region's --stats description:
// "dram power (<std>): channels=.. domains=.. dq=.. width=.. tx=.. cycles=.. active=.. idle=.. act=.. pre=.. rd=.. wr=.. ref.<cmd>=.. t.<name>=.."
// with counts summed over the controllers.
std::string format_dram_power(const std::vector<DramPowerCounts>& counts);
