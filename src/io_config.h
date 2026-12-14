#pragma once
#include <optional>
#include <string>
#include <unordered_map>

#include "addr_gen.h"
#include "intermittent_gate.h"

// --io-config (both DOT dialects, unlike --fu-config's --mapped-only
// restriction -- see fu_config.h for the sibling side-config-file
// precedent this follows): per-node intermittent-rate selection and/or
// memory-mapped-node configuration, loaded from a small text file.
//
// File format: one directive per non-blank, non-comment line (same `#`-
// to-EOL comment convention as hex_file.h/fu_config.h), keyed by node
// name -- the DOT node id for the raw dialect, the *original*-DFG node id
// (resolve_orig_id's result, via maps_to_op) for the mapped dialect, not
// the long hierarchical mapped name. A node may carry at most one rate=
// line and at most one mem= line (duplicate of either -> LoadError); a
// node may carry both (an AG tile whose own data channel is itself
// intermittent).
//
//   <node_name> rate=elastic
//   <node_name> rate=random p=<0..1> [seed=<uint64>]
//   <node_name> rate=duty active=<uint32> period=<uint32>
//   <node_name> mem=load|store [dimx=] [incx=] [ldx=] [startx=]
//                              [dimy=] [incy=] [ldy=] [starty=]
//                              [dimz=] [incz=] [ldz=] [startz=]
//                              base=<hex 0x... or decimal> [region=<name>]
//                              [max_outstanding=<u32>]   # load only
//                              [latency=<u32>]           # load only, see
//                                                         # below if region
//                                                         # names a
//                                                         # timing=ramulator
//                                                         # region
//   region <name> timing=fixed
//   region <name> timing=ramulator config=<path/to/exported.yaml> clock_ns=<float>
//
// `region` is keyed by its own literal first token (not a node name) --
// reserved; a DOT node named exactly "region" would collide with this
// (vanishingly unlikely, undocumented beyond this note). timing=fixed
// accepts no other key (pure documentation sugar, identical to never
// mentioning the region at all). timing=ramulator requires both config=
// (path to the output of `python3 -m ramulator export <script>.py -o
// <path>` -- see configs/ramulator_ddr4.py) and clock_ns= (dfsim's own
// cycle duration, in nanoseconds; see src/ramulator_timing_model.h). Once
// a region has timing=ramulator, every mem=load entry naming that
// region=<name> must NOT also set latency= (rejected as a LoadError --
// meaningless once DRAM timing determines completion); max_outstanding=
// keeps applying as normal (a tile-level concept, independent of which
// backend the region uses -- see memory_region.h). A region named by a
// `region` directive but never referenced by any mem= node is allowed
// (reusable config files); a region referenced by a mem= node but never
// given a `region` directive is NOT an error -- it simply keeps today's
// per-node timing=fixed behavior, zero required config. Duplicate
// `region <name>` directives for the same name are a LoadError.
//
// Any dim*/inc*/ld*/start* key omitted defaults to dim=1,inc=1,ld=0,
// start=0 for that axis (a single no-op pass contributing 0 to the
// address -- NOT dim=0, which is rejected: see addr_gen.h). region
// defaults to "default" -- a config that never mentions region= across
// every mem= node implicitly shares one region. base defaults to 0 but
// should normally be set explicitly. max_outstanding defaults to 8,
// latency defaults to 2 (both load-only; present on a mem=store line is a
// LoadError).
//
// rate=random without an explicit seed= requires `global_seed` to have
// been supplied (the caller's --seed, or a LoadError if neither is
// present) and derives this node's own seed from it, mixed with a hash of
// the node name -- reproducible from one --seed flag without having to
// hand-assign a seed per intermittent node, while still giving each node
// an independent (not literally shared) RNG stream.

struct MemNodeConfig {
  enum class Dir { Load, Store } dir;
  DimCfg x, y, z;
  uint32_t base = 0;
  std::string region = "default";
  uint32_t max_outstanding = 8;  // load only
  uint32_t latency = 2;          // load only, ignored (and must not be set)
                                  // once `region` has timing=ramulator
  bool latency_explicit = false; // true iff the user actually typed latency=
                                  // (vs. this just being the default) --
                                  // distinguishes the two for the
                                  // timing=ramulator rejection above.
};

struct IoNodeConfig {
  std::optional<RateConfig> rate;
  std::optional<MemNodeConfig> mem;
};

struct RegionConfig {
  enum class Timing { Fixed, Ramulator } timing = Timing::Fixed;
  std::string ramulator_config_path;  // timing=ramulator only
  double clock_ns = 0.0;              // timing=ramulator only
};

struct IoConfig {
  std::unordered_map<std::string, IoNodeConfig> nodes;
  std::unordered_map<std::string, RegionConfig> regions;
};

// Throws LoadError on a missing file, a malformed line, a duplicate rate=
// or mem= directive for the same node, an unknown key, a dim/inc/base out
// of range, max_outstanding/latency on a mem=store line, a rate=random
// line with neither seed= nor a usable global seed, a duplicate `region`
// directive for the same name, timing=ramulator missing config= or
// clock_ns=, or an unreadable config= path. (Content-validity of the
// config= YAML itself is NOT checked here -- only at Graph-build time,
// once a mem= node actually references the region; see
// src/ramulator_timing_model.h.)
IoConfig load_io_config(const std::string& path, uint64_t global_seed, bool have_global_seed);

// Warn (stderr) about each per-node entry of `cfg` that names none of
// `io_names`, the graph's input/output/mem node keys (own dialect: DOT ids;
// mapped netlist: original DFG ids). Such an entry is otherwise silently
// ignored. A warning, not an error, so a config shared by several graphs
// still loads.
void warn_unmatched_io_config(const IoConfig& cfg, const std::vector<std::string>& io_names);
