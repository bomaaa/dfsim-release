#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "alu_node.h"
#include "buffer_node.h"
#include "const_node.h"
#include "fork_node.h"
#include "io_config.h"
#include "mem_load_node.h"
#include "mem_store_node.h"
#include "memory_region.h"
#include "node.h"
#include "primitives.h"
#include "sink_node.h"
#include "source_node.h"
#include "timing_model.h"

// Owns all Nodes + Channels (Channels live inside each producer Node's
// outputs_ vector), adjacency, and load-time validation (§6.1, §6.2).
class Graph {
 public:
  // `io_config` (--io-config), if non-empty, selects an intermittent rate
  // for any opcode=input/output node and/or supplies the required address-
  // generation parameters for any opcode=mem_load/mem_store node, keyed by
  // each node's own DOT id. Empty (the default) is zero behavior change
  // for every graph that doesn't use mem_load/mem_store or rate=.
  static Graph load_from_dot(const std::string& path, const IoConfig& io_config = {},
                             const PrimitiveSet& prims = {});

  // Lightweight scan (parse only, no structural validation, no node
  // construction) returning (node_name, resolved_file_path) for every
  // opcode=input node -- the same file=/<name>.hex resolution
  // load_from_dot itself uses. Lets a caller (e.g. --random-inputs)
  // generate input files *before* attempting a real load, which would
  // otherwise fail trying to open files that don't exist yet.
  static std::vector<std::pair<std::string, std::string>> list_input_file_paths(
      const std::string& path);

  // Loads a CGRA-ME mapped-and-routed netlist (mapped_graph.cpp), not a
  // plain DFG in this simulator's own dialect. `orig_dfg_path` is the
  // original (unmapped) DFG the netlist was mapped from -- needed to
  // resolve maps_to_op/maps_to_val references (op mnemonics, const
  // values, input/output direction). `default_fifo_depth` sets the depth
  // for any bufferN node (the mapped format carries no per-node depth of
  // its own). `keep_wires` models every placeholder routing node
  // (mux/join/crossbar ports, ...) as an explicit zero-latency passthrough
  // (a ForkNode with fanout=1) instead of eliding them via edge-chain
  // contraction -- more trace/VCD detail, more nodes, slower to simulate.
  // `fu_config_path`, if non-empty, loads a FuConfig (fu_config.h)
  // restricting which op mnemonics a fpunit_Riken node may resolve to and
  // overriding their latency, for modeling a specific real PE variant --
  // different CGRA-ME PE generations wire this unit up with different
  // opcode counts and pipeline depths (see fu_config.h). Empty (the
  // default) keeps today's built-in alu_ops.cpp table, unrestricted.
  // `io_config` (--io-config), same as load_from_dot's: an original-DFG-
  // node-id-keyed node (via maps_to_op's resolved id, not the long
  // hierarchical mapped name) with a .mem entry is built as a
  // MemLoadNode/MemStoreNode instead of a SourceNode/SinkNode; a .rate
  // entry (with or without a .mem entry) sets its intermittent rate.
  static Graph load_from_mapped_dot(const std::string& mapped_path,
                                     const std::string& orig_dfg_path, int default_fifo_depth,
                                     bool keep_wires, const std::string& fu_config_path = "",
                                     const IoConfig& io_config = {},
                                     const PrimitiveSet& prims = {});

  // Mapped-format counterpart to list_input_file_paths: (node_name,
  // resolved_file_path) for every io-classified node whose original-DFG
  // opcode (via maps_to_op) is "input" -- EXCLUDING any node io_config
  // overrides to mem=load/mem=store (those are memory-mapped, not
  // flat-file; --random-inputs must not try to generate or load a .hex
  // file for one). Same default-file resolution load_from_mapped_dot
  // itself uses (<original_node_id>.hex) for every node it doesn't
  // exclude, so --random-inputs works the same way for both dialects.
  static std::vector<std::pair<std::string, std::string>> list_input_file_paths_mapped(
      const std::string& mapped_path, const std::string& orig_dfg_path,
      const IoConfig& io_config = {});

  std::vector<std::unique_ptr<Node>> nodes;
  std::vector<Node*> topo_order;  // Phase-A walk order, precomputed once (§5)
  // Parallel to `nodes`: true for a node every input of which comes from a
  // const, directly or through other such nodes (e.g. const -> buffer, or
  // const -> registered fork). Whatever it holds is a copy of a permanent
  // driver, not data in transit, so the drain check and the deadlock report
  // ignore it, as they ignore the const itself. Set by mark_const_fed().
  std::vector<bool> const_fed;
  void mark_const_fed();
  std::vector<SourceNode*> sources;
  std::vector<SinkNode*> sinks;
  std::vector<MemLoadNode*> mem_loads;
  std::vector<MemStoreNode*> mem_stores;
  // Name -> region, shared by every MemLoadNode/MemStoreNode referencing
  // it (lazily created on first reference; a mem= line that omits
  // region= implicitly shares the "default" region with every other node
  // that also omits region=).
  std::unordered_map<std::string, std::unique_ptr<MemoryRegion>> mem_regions;
  // Owns every PRIVATE (non-region-shared) IMemoryTimingModel -- one per
  // mem_load/mem_store node whose region has no `timing=ramulator`
  // directive (today's original per-node latency= behavior). A
  // region-shared model lives in that MemoryRegion's own shared_timing()
  // instead (memory_region.h) -- nodes themselves never own timing-model
  // memory either way, only ever hold a raw, non-owning pointer.
  std::vector<std::unique_ptr<IMemoryTimingModel>> private_timing_models;
  // Name -> `cache` directive's timing model (region_timing.h), created
  // with its region; mem= nodes naming cache= use it instead of the
  // region's own model.
  struct MemCache {
    std::string region;
    std::unique_ptr<IMemoryTimingModel> model;
  };
  std::unordered_map<std::string, MemCache> mem_caches;
  // Program mode: the persistent memory system (io_config.system) whose
  // regions and caches this graph uses instead of mem_regions/mem_caches,
  // which then stay empty. Never owned here.
  MemorySystem* memory_system = nullptr;

 private:
  Graph() = default;
};
