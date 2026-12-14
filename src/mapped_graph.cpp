// Loader for a CGRA-ME mapped-and-routed netlist (--mapped), as distinct
// from this simulator's own DFG dialect (graph.cpp). See the design notes
// in ref/dataflow_simulator_spec.md's project history for the full rationale;
// summarized here:
//
// Every declared node's *last* dot-separated name fragment (e.g. "in_a"
// in "0:pe_c7_r2.FuncUnit.FuncUnit_FPALU.in_a") classifies it:
//   io              -> SourceNode or SinkNode (direction from the original
//                       DFG's opcode, via maps_to_op)
//   reg             -> BufferNode(depth=1) -- a single pipeline register
//   bufferN         -> BufferNode(depth=<its own depth= attribute, if any
//                       -- see scripts/override_buffer_depth.py -- else
//                       the CLI --fifo-depth default; CGRA-ME's own output
//                       never carries a depth= attribute of its own>)
//   fork            -> ForkNode(fanout = its own out-degree)
//   fpunit_Riken    -> AluNode (op resolved via maps_to_op against the
//                       original DFG's op table; operand ports come from
//                       its direct predecessors' own in_a/in_b/in_c names,
//                       rank-assigned exactly like the raw-DFG loader's
//                       operand=inN handling -- same mechanism, different
//                       source of port names)
//   const           -> ConstNode (not one of the caller's five named
//                       categories, but not "purely combinatorial" either:
//                       a wire can't originate a brand-new value, so this
//                       is treated as a sixth always-real category,
//                       resolved via maps_to_op's constVal)
//   anything else   -> a "wire": either elided entirely via edge-chain
//                       contraction (default -- verified empirically that
//                       no wire node in this format ever has fan-out > 1,
//                       since real fan-out always goes through an explicit
//                       fork instead, so contraction is lossless and
//                       unambiguous) or modeled as an explicit zero-latency
//                       passthrough (--keep-wires: a ForkNode with
//                       fanout=1, more trace/VCD detail at a real
//                       performance cost)
#include "graph.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <unordered_map>

#include "alu_ops.h"
#include "dot_attr_helpers.h"
#include "dot_parser.h"
#include "errors.h"
#include "fu_config.h"
#include "hex_file.h"
#include "ramulator_timing_model.h"
#include "memory_system.h"
#include "region_timing.h"
#include "topology.h"

namespace {

std::string last_fragment(const std::string& name) {
  size_t pos = name.find_last_of('.');
  return pos == std::string::npos ? name : name.substr(pos + 1);
}

enum class Kind { Wire, Io, Reg, Buffer, Fork, Fpu, Const };

// Role table: the last name fragment of a mapped (CGRA-ME) primitive says
// what role it plays; its behavior comes from the PrimitiveSet, never from
// the name. Every CGRA-ME build dfsim reads uses these cell names except
// for the FP unit: RIKEN_Batch (dfsim/cgra-me) calls it `fpunit_Riken`,
// upstream elastic_RIKEN `fpunit`. Anything not listed is a wire/port
// (elided); a wire carrying an operation (maps_to_op) is rejected rather
// than silently dropped, so an unknown cell name can't pass as a wire.
struct RoleName {
  const char* last;
  Kind kind;
  bool prefix;  // `last` matches as a prefix (bufferN)
};
constexpr RoleName kRoles[] = {
    {"io", Kind::Io, false},          {"reg", Kind::Reg, false},
    {"fork", Kind::Fork, false},      {"fpunit_Riken", Kind::Fpu, false},
    {"fpunit", Kind::Fpu, false},     {"const", Kind::Const, false},
    {"buffer", Kind::Buffer, true},
};

Kind classify(const std::string& last) {
  for (const auto& r : kRoles) {
    if (r.prefix ? last.rfind(r.last, 0) == 0 : last == r.last) return r.kind;
  }
  return Kind::Wire;
}

std::string to_lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// maps_to_val values look like "Node0x..._dup2_out" (a VALUE reference:
// base id + optional duplication suffix + trailing "_out"); maps_to_op
// values look like "Node0x..._dup2" (an OPERATION/NODE reference: base id
// + optional duplication suffix, no "_out"). Both resolve to the same
// original-DFG node id once stripped -- CGRA-ME duplicates a value's
// producer (e.g. a const feeding many placements) rather than routing one
// instance everywhere, tagging each physical copy _dup0/_dup1/....
std::string resolve_orig_id(std::string s) {
  if (s.size() > 4 && s.compare(s.size() - 4, 4, "_out") == 0) s.resize(s.size() - 4);
  size_t pos = s.rfind("_dup");
  if (pos != std::string::npos) {
    size_t k = pos + 4;
    bool all_digits = k < s.size();
    for (size_t j = k; j < s.size(); ++j) {
      if (!std::isdigit(static_cast<unsigned char>(s[j]))) { all_digits = false; break; }
    }
    if (all_digits) s.resize(pos);
  }
  return s;
}

struct OrigInfo {
  std::string opcode;  // lowercased
  bool has_const_val = false;
  uint32_t const_val = 0;
};

std::unordered_map<std::string, OrigInfo> load_orig_dfg_info(const std::string& path) {
  DotGraph dg = parse_dot_file(path);
  std::unordered_map<std::string, OrigInfo> result;
  for (auto& nd : dg.node_decls) {
    const std::string* op = nd.attrs.find("opcode");
    if (!op) continue;
    OrigInfo info;
    info.opcode = to_lower(*op);
    if (info.opcode == "const") {
      const std::string* cv = nd.attrs.find("constVal");
      if (cv) {
        try {
          size_t idx = 0;
          unsigned long v = std::stoul(*cv, &idx, 10);
          if (idx != cv->size() || v > 0xFFFFFFFFUL) throw std::invalid_argument("range");
          info.const_val = static_cast<uint32_t>(v);
          info.has_const_val = true;
        } catch (const std::exception&) {
          throw LoadError("original DFG '" + path + "': node '" + nd.name + "': constVal='" +
                           *cv + "' must be an unsigned 32-bit decimal integer");
        }
      }
    }
    result[nd.name] = std::move(info);
  }
  return result;
}

// Every call site resolves a maps_to_op reference; hardcoding the field
// name (rather than taking it as a parameter) sidesteps binding a string
// literal to a by-const-ref parameter at every call site, which GCC 16's
// -Wdangling-reference flags (a false positive here -- the returned
// reference is into `orig`, never into the literal -- but avoiding the
// pattern entirely is simpler than reasoning about it at each call site).
const OrigInfo& lookup_orig(const std::unordered_map<std::string, OrigInfo>& orig,
                             const std::string& raw_ref, const std::string& mapped_node_name) {
  std::string id = resolve_orig_id(raw_ref);
  auto it = orig.find(id);
  if (it == orig.end()) {
    throw LoadError("mapped node '" + mapped_node_name + "': maps_to_op='" + raw_ref +
                     "' resolves to '" + id + "', not found (with an opcode) in the original DFG");
  }
  return it->second;
}

}  // namespace

namespace {

// Lazily creates (on first reference) and returns the named MemoryRegion
// out of g.mem_regions -- mirrors graph.cpp's own helper of the same
// name/shape (both files already duplicate small helpers like to_lower
// rather than share a cross-TU utility for something this small).
MemoryRegion* get_or_create_region(Graph& g, const std::string& name, const IoConfig& io_config) {
  if (g.memory_system) return g.memory_system->region(name);  // program mode
  auto& up = g.mem_regions[name];
  if (!up) {
    up = std::make_unique<MemoryRegion>(name);
    auto it = io_config.regions.find(name);
    if (it != io_config.regions.end()) {
      RegionTiming t = make_region_timing(name, it->second, io_config);
      up->set_shared_timing(std::move(t.region));
      for (auto& [cache, model] : t.caches) g.mem_caches[cache] = {name, std::move(model)};
    }
  }
  return up.get();
}

// Mirrors graph.cpp's own helper of the same name/shape -- see there for
// the full rationale.
IMemoryTimingModel* resolve_timing_model(Graph& g, const MemNodeConfig& mc, MemoryRegion* region) {
  if (!mc.cache.empty()) {
    // load_io_config already checked the cache exists, serves this node's
    // region and that the region has timing=ramulator, and the region was
    // created (with its caches) just before this call.
    if (mc.latency_explicit) {
      throw LoadError("cache '" + mc.cache + "' is in front of a timing=ramulator region; latency= is not "
                      "allowed on a mem= node using it");
    }
    return g.memory_system ? g.memory_system->cache(mc.cache) : g.mem_caches.at(mc.cache).model.get();
  }
  if (IMemoryTimingModel* shared = region->shared_timing()) {
    if (mc.latency_explicit) {
      throw LoadError("region '" + mc.region +
                       "' has a shared timing model (timing=ramulator or spm); latency= is not "
                       "allowed on a mem= node referencing it (the region's timing determines "
                       "completion, not a per-node fixed delay)");
    }
    return shared;
  }
  auto model = std::make_unique<FixedLatencyTimingModel>(mc.latency);
  IMemoryTimingModel* raw = model.get();
  g.private_timing_models.push_back(std::move(model));
  return raw;
}

}  // namespace

Graph Graph::load_from_mapped_dot(const std::string& mapped_path, const std::string& orig_dfg_path,
                                   int default_fifo_depth, bool keep_wires,
                                   const std::string& fu_config_path, const IoConfig& io_config,
                                   const PrimitiveSet& prims) {
  bool have_fu_config = !fu_config_path.empty();
  FuConfig fu_config = have_fu_config ? load_fu_config(fu_config_path) : FuConfig{};

  auto orig = load_orig_dfg_info(orig_dfg_path);
  DotGraph dg = parse_dot_file(mapped_path);
  Graph g;
  g.memory_system = io_config.system;

  size_t n = dg.node_decls.size();
  std::unordered_map<std::string, size_t> name_to_idx;
  name_to_idx.reserve(n);
  for (size_t i = 0; i < n; ++i) name_to_idx[dg.node_decls[i].name] = i;

  std::vector<std::vector<size_t>> out_edges(n), in_edges(n);
  for (size_t ei = 0; ei < dg.edge_decls.size(); ++ei) {
    auto& e = dg.edge_decls[ei];
    auto itf = name_to_idx.find(e.from);
    auto itt = name_to_idx.find(e.to);
    if (itf == name_to_idx.end()) {
      throw LoadError("mapped graph '" + mapped_path + "': edge references undeclared node '" +
                       e.from + "'");
    }
    if (itt == name_to_idx.end()) {
      throw LoadError("mapped graph '" + mapped_path + "': edge references undeclared node '" +
                       e.to + "'");
    }
    out_edges[itf->second].push_back(ei);
    in_edges[itt->second].push_back(ei);
  }

  std::vector<Kind> kind(n);
  for (size_t i = 0; i < n; ++i) {
    kind[i] = classify(last_fragment(dg.node_decls[i].name));
    if (kind[i] == Kind::Wire && dg.node_decls[i].attrs.find("maps_to_op")) {
      throw LoadError("mapped node '" + dg.node_decls[i].name +
                       "': carries an operation (maps_to_op) but its cell name '" +
                       last_fragment(dg.node_decls[i].name) + "' is not a known primitive role");
    }
  }

  // --- Fpu op/arity/operand-slot resolution --------------------------------
  // Independent of keep/remove-wires mode: the in_a/in_b/in_c wire is
  // always the direct (1-hop) predecessor of fpunit_Riken in this format,
  // regardless of how the rest of the chain further upstream gets
  // resolved. Reuses the same rank-based (sort distinct keys, assign by
  // rank) approach the raw-DFG loader uses for operand=inN, just fed from
  // a different source of port names -- see graph.cpp's
  // "operand/port attribute validation" for the sibling logic.
  std::vector<const OpInfo*> fpu_op(n, nullptr);
  // Per-node latency: op_info->default_latency unless --fu-config overrides
  // it for the configured PE variant (see fu_config.h).
  std::vector<int> fpu_latency(n, 0);
  std::unordered_map<size_t, int> edge_operand_slot;  // edge idx -> slot (Fpu targets only)
  for (size_t i = 0; i < n; ++i) {
    if (kind[i] != Kind::Fpu) continue;
    auto& nd = dg.node_decls[i];
    const std::string* op_ref = nd.attrs.find("maps_to_op");
    if (!op_ref) {
      throw LoadError("mapped node '" + nd.name + "': fpunit node missing 'maps_to_op'");
    }
    const OrigInfo& oi = lookup_orig(orig, *op_ref, nd.name);
    const OpInfo* op_info = find_op(oi.opcode);
    if (!op_info) {
      throw LoadError("mapped node '" + nd.name + "': maps_to_op resolves to unrecognized opcode '" +
                       oi.opcode + "'");
    }
    if (have_fu_config && !fu_config.allows(oi.opcode)) {
      throw LoadError("mapped node '" + nd.name + "': op '" + oi.opcode +
                       "' is not supported by the configured FU variant ('" + fu_config_path + "')");
    }
    fpu_op[i] = op_info;
    fpu_latency[i] = have_fu_config ? fu_config.ops.at(oi.opcode).latency
                                    : prims.latency_of(oi.opcode, op_info->default_latency);

    std::vector<std::pair<int, size_t>> keyed;
    for (size_t ei : in_edges[i]) {
      std::string port = last_fragment(dg.edge_decls[ei].from);
      if (port.size() != 4 || port.compare(0, 3, "in_") != 0 || port[3] < 'a' || port[3] > 'z') {
        throw LoadError("mapped node '" + nd.name + "': unexpected fpunit predecessor port '" +
                         port + "' (expected in_a/in_b/in_c)");
      }
      keyed.push_back({port[3] - 'a', ei});
    }
    std::sort(keyed.begin(), keyed.end());
    for (size_t k = 1; k < keyed.size(); ++k) {
      if (keyed[k].first == keyed[k - 1].first) {
        throw LoadError("mapped node '" + nd.name + "': two operand edges target the same port");
      }
    }
    if (static_cast<int>(keyed.size()) != op_info->arity) {
      throw LoadError("mapped node '" + nd.name + "': op '" + oi.opcode + "' expects arity " +
                       std::to_string(op_info->arity) + ", found " +
                       std::to_string(keyed.size()) + " operand edge(s)");
    }
    for (int slot = 0; slot < op_info->arity; ++slot) edge_operand_slot[keyed[slot].second] = slot;
  }

  // --- Const value resolution ----------------------------------------------
  std::vector<uint32_t> const_val(n, 0);
  for (size_t i = 0; i < n; ++i) {
    if (kind[i] != Kind::Const) continue;
    auto& nd = dg.node_decls[i];
    const std::string* op_ref = nd.attrs.find("maps_to_op");
    if (!op_ref) throw LoadError("mapped node '" + nd.name + "': const node missing 'maps_to_op'");
    const OrigInfo& oi = lookup_orig(orig, *op_ref, nd.name);
    if (!oi.has_const_val) {
      throw LoadError("mapped node '" + nd.name +
                       "': maps_to_op does not resolve to a const node with a constVal");
    }
    const_val[i] = oi.const_val;
  }

  // --- IO direction + default file path resolution --------------------------
  // Defaults to <original_node_id>.hex (not the long mapped hierarchical
  // name) specifically so hex files already generated for a raw-DFG run
  // (by hand, or via --random-inputs) can be reused unmodified for the
  // mapped-graph run -- the whole point being an apples-to-apples
  // comparison of the same input data through two different netlists.
  std::vector<bool> io_is_input(n, false);
  std::vector<std::string> io_file(n);
  // Parallel to io_file: the bare original-DFG node id (before ".hex" is
  // appended), the same stable identity --io-config keys its entries by
  // (see io_config.h) -- kept here so the Kind::Io construction step below
  // doesn't need to re-derive it from io_file[i] by stripping ".hex".
  std::vector<std::string> io_orig_id(n);
  for (size_t i = 0; i < n; ++i) {
    if (kind[i] != Kind::Io) continue;
    auto& nd = dg.node_decls[i];
    const std::string* op_ref = nd.attrs.find("maps_to_op");
    if (!op_ref) throw LoadError("mapped node '" + nd.name + "': io node missing 'maps_to_op'");
    std::string orig_id = resolve_orig_id(*op_ref);
    const OrigInfo& oi = lookup_orig(orig, *op_ref, nd.name);
    if (oi.opcode == "input") {
      io_is_input[i] = true;
    } else if (oi.opcode == "output") {
      io_is_input[i] = false;
    } else {
      throw LoadError("mapped node '" + nd.name + "': maps_to_op resolves to opcode '" +
                       oi.opcode + "', expected input or output");
    }
    io_orig_id[i] = orig_id;
    io_file[i] = orig_id + ".hex";
  }

  // --- Construct dfsim Node objects -----------------------------------------
  std::vector<Node*> raw(n, nullptr);
  for (size_t i = 0; i < n; ++i) {
    auto& nd = dg.node_decls[i];
    std::unique_ptr<Node> node;
    switch (kind[i]) {
      case Kind::Wire:
        if (!keep_wires) continue;  // elided entirely (default)
        // A ForkNode with fanout=1 is behaviorally identical to a plain
        // single-input/single-output zero-latency passthrough (its
        // per-branch "sent" bookkeeping degenerates to a no-op with only
        // one branch) -- reusing it here avoids a second, parallel
        // implementation of the same node type.
        node = std::make_unique<ForkNode>(nd.name, 1);
        break;
      case Kind::Io: {
        auto cfg_it = io_config.nodes.find(io_orig_id[i]);
        bool have_cfg = cfg_it != io_config.nodes.end();
        RateConfig rate = (have_cfg && cfg_it->second.rate) ? *cfg_it->second.rate : RateConfig{};
        if (have_cfg && cfg_it->second.mem) {
          // --io-config overrides this io node to a memory-mapped
          // address-generator port instead of flat-file IO -- direction
          // must agree with the original DFG's own input/output opcode
          // (io_is_input[i]), independent of whichever file io_file[i]
          // would otherwise have defaulted to (unused in this branch).
          const MemNodeConfig& mc = *cfg_it->second.mem;
          bool wants_load = mc.dir == MemNodeConfig::Dir::Load;
          if (wants_load != io_is_input[i]) {
            throw LoadError("mapped node '" + nd.name + "' (original id '" + io_orig_id[i] +
                             "') is opcode=" + (io_is_input[i] ? "input" : "output") +
                             " in the original DFG, but --io-config's mem= entry for it says mem=" +
                             (wants_load ? "load" : "store") + " (direction mismatch)");
          }
          AddressGenerator ag(mc.x, mc.y, mc.z, mc.base);
          MemoryRegion* region = get_or_create_region(g, mc.region, io_config);
          IMemoryTimingModel* timing_model = resolve_timing_model(g, mc, region);
          if (wants_load) {
            auto mp = std::make_unique<MemLoadNode>(nd.name, ag, region, mc.max_outstanding,
                                                      timing_model, rate);
            raw[i] = mp.get();
            g.mem_loads.push_back(mp.get());
            node = std::move(mp);
          } else {
            auto mp = std::make_unique<MemStoreNode>(nd.name, ag, region, timing_model, rate, mc.accumulate);
            raw[i] = mp.get();
            g.mem_stores.push_back(mp.get());
            node = std::move(mp);
          }
        } else if (io_is_input[i]) {
          auto values = load_hex_file(io_file[i], nd.name);
          if (values.empty()) {
            std::cerr << "warning: input '" << nd.name << "' file '" << io_file[i]
                       << "' has 0 values; it will never produce output\n";
          }
          auto sp = std::make_unique<SourceNode>(nd.name, std::move(values), rate);
          raw[i] = sp.get();
          g.sources.push_back(sp.get());
          node = std::move(sp);
        } else {
          auto sp = std::make_unique<SinkNode>(nd.name, io_file[i], /*expect_count=*/-1, rate);
          raw[i] = sp.get();
          g.sinks.push_back(sp.get());
          node = std::move(sp);
        }
        break;
      }
      case Kind::Reg:
        node = std::make_unique<BufferNode>(nd.name, prims.reg_depth, std::nullopt, prims.reg);
        break;
      case Kind::Buffer: {
        // Optional per-node override (spec extension beyond CGRA-ME's own
        // output, which carries no per-node depth at all -- see
        // scripts/override_buffer_depth.py): a bufferN node with an
        // explicit depth= attribute uses it; otherwise falls back to the
        // CLI-wide --fifo-depth, exactly as before.
        int depth = parse_int_attr(nd.attrs, "depth", nd.name, /*min_val=*/1, default_fifo_depth);
        node = std::make_unique<BufferNode>(nd.name, depth, std::nullopt, prims.buffer);
        break;
      }
      case Kind::Fork:
        node = std::make_unique<ForkNode>(nd.name, static_cast<int>(out_edges[i].size()), prims.fork);
        break;
      case Kind::Fpu:
        node = std::make_unique<AluNode>(nd.name, fpu_op[i]->op, fpu_op[i]->arity, fpu_latency[i], prims.fu);
        break;
      case Kind::Const:
        node = std::make_unique<ConstNode>(nd.name, const_val[i]);
        break;
    }
    if (node) {
      raw[i] = node.get();
      g.nodes.push_back(std::move(node));
    }
  }

  // --- Wire --------------------------------------------------------------
  std::unordered_map<Node*, std::vector<Node*>> adjacency;
  auto connect_input = [&](size_t consumer_idx, Channel* ch, size_t direct_edge_for_slot) {
    Node* consumer = raw[consumer_idx];
    switch (kind[consumer_idx]) {
      case Kind::Wire:
        static_cast<ForkNode*>(consumer)->set_input(ch);
        break;
      case Kind::Io:
        // An output io node is a SinkNode unless --io-config turned it into
        // a MemStoreNode; a blind static_cast to SinkNode here left every
        // mapped mem=store node's input unwired (segfault on cycle 0).
        if (auto* ms = dynamic_cast<MemStoreNode*>(consumer)) {
          ms->set_input(ch);
        } else {
          static_cast<SinkNode*>(consumer)->set_input(ch);
        }
        break;
      case Kind::Reg:
      case Kind::Buffer:
        static_cast<BufferNode*>(consumer)->set_input(ch);
        break;
      case Kind::Fork:
        static_cast<ForkNode*>(consumer)->set_input(ch);
        break;
      case Kind::Fpu:
        static_cast<AluNode*>(consumer)->set_input(edge_operand_slot.at(direct_edge_for_slot), ch);
        break;
      case Kind::Const:
        throw LoadError("internal error: const node cannot be an edge target");
    }
  };

  std::vector<int> next_out_index(n, 0);
  if (keep_wires) {
    for (size_t i = 0; i < n; ++i) {
      if (!raw[i]) continue;
      for (size_t ei : out_edges[i]) {
        auto& e = dg.edge_decls[ei];
        int out_idx = (kind[i] == Kind::Fork) ? next_out_index[i]++ : 0;
        Channel* ch = &raw[i]->outputs_mut()[out_idx];
        size_t to_idx = name_to_idx[e.to];
        connect_input(to_idx, ch, ei);
        adjacency[raw[i]].push_back(raw[to_idx]);
      }
    }
  } else {
    // Trace forward through the (fan-out<=1, verified) wire chain until
    // reaching the next real node. Returns that node's index and the
    // *direct* edge feeding it, so edge_operand_slot (keyed by edge index)
    // resolves correctly no matter how many wire hops preceded it.
    auto trace_forward = [&](size_t edge_idx) -> std::pair<size_t, size_t> {
      size_t last_edge = edge_idx;
      size_t cur = name_to_idx[dg.edge_decls[last_edge].to];
      while (kind[cur] == Kind::Wire) {
        if (out_edges[cur].size() != 1) {
          throw LoadError("mapped node '" + dg.node_decls[cur].name +
                           "': wire node has fan-out " + std::to_string(out_edges[cur].size()) +
                           " (expected exactly 1) -- cannot contract; rerun with --keep-wires");
        }
        last_edge = out_edges[cur][0];
        cur = name_to_idx[dg.edge_decls[last_edge].to];
      }
      return {cur, last_edge};
    };

    for (size_t i = 0; i < n; ++i) {
      if (!raw[i]) continue;  // Kind::Wire, elided
      for (size_t ei : out_edges[i]) {
        auto [to_idx, direct_edge] = trace_forward(ei);
        int out_idx = (kind[i] == Kind::Fork) ? next_out_index[i]++ : 0;
        Channel* ch = &raw[i]->outputs_mut()[out_idx];
        connect_input(to_idx, ch, direct_edge);
        adjacency[raw[i]].push_back(raw[to_idx]);
      }
    }
  }

  // --- Combinational-loop check + Phase-A topo order, shared with every ---
  // --- other DOT-dialect loader (topology.h). -------------------------------
  {
    std::vector<Node*> node_ptrs;
    node_ptrs.reserve(g.nodes.size());
    for (auto& np : g.nodes) node_ptrs.push_back(np.get());

    std::vector<std::vector<Node*>> adj_list;
    adj_list.reserve(g.nodes.size());
    for (auto& np : g.nodes) {
      auto it = adjacency.find(np.get());
      adj_list.push_back(it == adjacency.end() ? std::vector<Node*>{} : it->second);
    }
    g.topo_order = validate_and_order_topology(node_ptrs, adj_list);
  }
  g.mark_const_fed();
  {
    std::vector<std::string> io_names;
    for (size_t i = 0; i < n; ++i) {
      if (kind[i] == Kind::Io) io_names.push_back(io_orig_id[i]);
    }
    warn_unmatched_io_config(io_config, io_names);
  }

  return g;
}

std::vector<std::pair<std::string, std::string>> Graph::list_input_file_paths_mapped(
    const std::string& mapped_path, const std::string& orig_dfg_path, const IoConfig& io_config) {
  auto orig = load_orig_dfg_info(orig_dfg_path);
  DotGraph dg = parse_dot_file(mapped_path);
  std::vector<std::pair<std::string, std::string>> result;
  for (auto& nd : dg.node_decls) {
    if (last_fragment(nd.name) != "io") continue;
    const std::string* op_ref = nd.attrs.find("maps_to_op");
    if (!op_ref) continue;  // will be a load error later; not this function's job to catch
    std::string orig_id = resolve_orig_id(*op_ref);
    auto it = orig.find(orig_id);
    if (it == orig.end() || it->second.opcode != "input") continue;
    // Skip any node --io-config overrides to mem=load/mem=store -- it's
    // memory-mapped, not flat-file; --random-inputs must not try to
    // generate (or load_from_mapped_dot later try to load) a .hex file
    // for one.
    auto cfg_it = io_config.nodes.find(orig_id);
    if (cfg_it != io_config.nodes.end() && cfg_it->second.mem) continue;
    result.push_back({nd.name, orig_id + ".hex"});
  }
  return result;
}
