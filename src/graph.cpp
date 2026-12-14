#include "graph.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <unordered_map>

#include "alu_ops.h"
#include "const_node.h"
#include "dot_attr_helpers.h"
#include "dot_parser.h"
#include "errors.h"
#include "hex_file.h"
#include "ramulator_timing_model.h"
#include "memory_system.h"
#include "region_timing.h"
#include "topology.h"

namespace {

enum class NodeKind { Source, Sink, Buffer, Fork, Alu, Const, MemLoad, MemStore };

// Everything known about a node before the actual Node subclass is built.
struct Pending {
  DotNodeDecl decl;
  NodeKind kind;
  std::string file;
  int depth = 1;
  std::optional<uint32_t> initial;  // buffer pre-seed, spec extension (see elastic_fifo.h)
  const OpInfo* op_info = nullptr;
  int latency = 0;
  int expect_count = -1;  // -1 = not set
  uint32_t const_val = 0;
  // Implementation of this node's primitive: the preset's choice for its
  // role, or an explicit per-node impl= attribute (primitives.h).
  FifoImpl fifo_impl = FifoImpl::AcceptOnDequeue;
  ForkImpl fork_impl = ForkImpl::Combinational;
  FuImpl fu_impl = FuImpl::PerStageElastic;
};

// Lazily creates (on first reference) and returns the named MemoryRegion
// out of g.mem_regions -- shared by every mem_load/mem_store node that
// references the same name (--io-config's region=, defaulting to
// "default"), per the memory-mapped-IO plan's "named regions, shared by
// default" decision. On first creation, resolves io_config's `region
// <name> timing=ramulator` directive (if any) into a real, region-shared
// IMemoryTimingModel -- see the Ramulator2-backed memory timing model
// plan. A region with no directive, or timing=fixed, keeps
// shared_timing()==nullptr (today's exact per-node behavior).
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

// Resolves the IMemoryTimingModel a MemLoadNode/MemStoreNode should use:
// the region's shared model if it has one (rejecting a conflicting
// latency= on this node), otherwise a fresh private FixedLatencyTimingModel
// owned by g.private_timing_models (today's exact original behavior).
// Shared by both NodeKind::MemLoad and NodeKind::MemStore construction
// below -- mc.latency_explicit is only ever true for a load entry (the
// parser rejects latency= on a mem=store line outright), so this check is
// always a no-op for stores.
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

std::string to_lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// Every node with out-degree > 1 that is not itself an explicit `fork`
// gets a synthetic fork spliced in between it and its consumers.
//
// Extension beyond the base spec, required to consume DFGs from external
// toolchains (e.g. an HLS/dataflow compiler's dump): those graphs use
// ordinary SSA-style def-use edges, where a value used by N consumers is
// just N edges from the same producer -- there's no notion of "this
// fan-out needs physical replication hardware" in the source format. Our
// elastic-handshake model, by contrast, requires an explicit Fork for any
// real fan-out (that's how per-branch backpressure stays well-defined --
// see fork_node.h and the duplicate-delivery bug that motivated it).
// Rather than reject every such graph, silently splice in the Fork this
// model needs: rewrite `producer -> {c1, c2, ...}` into
// `producer -> synthetic_fork -> {c1, c2, ...}`, preserving each original
// edge's `to` and attributes untouched (only `from` changes).
//
// This does relax what used to be a hard load-time rejection ("out-degree
// > 1 on a non-fork node is illegal") into an accepted, auto-handled case.
// An explicit `fork` node (out-degree >= 2 natively) is left completely
// alone -- this only fires for *other* node kinds.
void insert_implicit_forks(DotGraph& dg) {
  std::unordered_map<std::string, std::string> opcode_of;
  for (auto& nd : dg.node_decls) {
    const std::string* op = nd.attrs.find("opcode");
    opcode_of[nd.name] = op ? to_lower(*op) : "";
  }
  std::unordered_map<std::string, std::vector<size_t>> out_by_name;
  for (size_t i = 0; i < dg.edge_decls.size(); ++i) {
    out_by_name[dg.edge_decls[i].from].push_back(i);
  }
  int counter = 0;
  for (auto& kv : out_by_name) {
    const std::string& name = kv.first;
    std::vector<size_t>& idxs = kv.second;
    if (idxs.size() <= 1) continue;
    if (opcode_of[name] == "fork") continue;  // already explicit, leave it alone

    std::string fork_name;
    do {
      fork_name = "__auto_fork_" + name + "_" + std::to_string(counter++);
    } while (opcode_of.count(fork_name));

    AttrList attrs;
    attrs.map["opcode"] = "fork";
    dg.node_decls.push_back({fork_name, attrs, -1});
    opcode_of[fork_name] = "fork";
    dg.edge_decls.push_back({name, fork_name, AttrList{}, -1});
    for (size_t ei : idxs) dg.edge_decls[ei].from = fork_name;
  }
}

// constVal is a *decimal* raw uint32 bit pattern (e.g. 2147483648 for
// -0.0f's sign bit) -- unlike every other numeric attribute in this
// loader, it can exceed INT32_MAX, so it needs its own unsigned parser
// rather than parse_int_attr's signed std::stoi.
uint32_t parse_uint32_decimal_attr(const AttrList& attrs, const std::string& key,
                                    const std::string& node_name) {
  const std::string* v = attrs.find(key);
  if (!v) throw LoadError("const node '" + node_name + "': missing required '" + key + "' attribute");
  try {
    size_t idx = 0;
    unsigned long val = std::stoul(*v, &idx, 10);
    if (idx != v->size()) throw std::invalid_argument("trailing characters");
    if (val > 0xFFFFFFFFUL) throw std::out_of_range("exceeds 32 bits");
    return static_cast<uint32_t>(val);
  } catch (const std::exception&) {
    throw LoadError("const node '" + node_name + "': attribute '" + key + "'='" + *v +
                     "' must be an unsigned 32-bit decimal integer");
  }
}

// Same 8-hex-digit format as the input/output files (§4.4), for the
// `initial=` buffer pre-seed attribute (spec extension, see elastic_fifo.h).
std::optional<uint32_t> parse_hex32_attr(const AttrList& attrs, const std::string& key,
                                          const std::string& node_name) {
  const std::string* v = attrs.find(key);
  if (!v) return std::nullopt;
  bool ok = v->size() == 8 && std::all_of(v->begin(), v->end(), [](char c) {
              return std::isxdigit(static_cast<unsigned char>(c));
            });
  if (!ok) {
    throw LoadError("node '" + node_name + "': attribute '" + key + "'='" + *v +
                     "' must be exactly 8 hex digits");
  }
  return static_cast<uint32_t>(std::stoul(*v, nullptr, 16));
}

// Extracts the 0-based "operand slot key" an inbound edge specifies for a
// multi-operand alu node. Accepts two synonymous conventions:
//   port=<letter>     a=0, b=1, c=2, ... (this project's own convention)
//   operand=in<N>      e.g. in0, in1, in2 (this project's DFG source
//                       toolchain's convention -- note N need not be
//                       contiguous from 0: this toolchain's binary fadd/
//                       fsub nodes use {in0,in2}, skipping in1, apparently
//                       reserved for a predicate/select slot on other
//                       instruction kinds. See resolve_operand_slots.)
// Returns nullopt if neither attribute is present.
std::optional<int> edge_operand_key(const AttrList& attrs, const std::string& edge_desc) {
  const std::string* port = attrs.find("port");
  const std::string* operand = attrs.find("operand");
  if (port && operand) {
    throw LoadError("edge " + edge_desc + ": specify only one of 'port' or 'operand', not both");
  }
  if (port) {
    if (port->size() != 1 || (*port)[0] < 'a' || (*port)[0] > 'z') {
      throw LoadError("edge " + edge_desc + ": 'port' must be a single letter a-z");
    }
    return (*port)[0] - 'a';
  }
  if (operand) {
    bool ok = operand->size() >= 3 && (*operand)[0] == 'i' && (*operand)[1] == 'n' &&
              std::all_of(operand->begin() + 2, operand->end(), [](char c) {
                return std::isdigit(static_cast<unsigned char>(c));
              });
    if (!ok) {
      throw LoadError("edge " + edge_desc +
                       ": 'operand' must be of the form 'inN' (e.g. in0, in1, in2)");
    }
    return std::stoi(operand->substr(2));
  }
  return std::nullopt;
}

// Shared by load_from_dot and list_input_file_paths, so the two can never
// drift: an explicit file= attribute wins, otherwise default to
// <node_name>.hex in the current directory.
std::string resolve_io_file(const AttrList& attrs, const std::string& node_name) {
  const std::string* f = attrs.find("file");
  return f ? *f : (node_name + ".hex");
}

}  // namespace

std::vector<std::pair<std::string, std::string>> Graph::list_input_file_paths(
    const std::string& path) {
  DotGraph dg = parse_dot_file(path);
  std::vector<std::pair<std::string, std::string>> result;
  for (auto& nd : dg.node_decls) {
    const std::string* op = nd.attrs.find("opcode");
    if (op && to_lower(*op) == "input") {
      result.push_back({nd.name, resolve_io_file(nd.attrs, nd.name)});
    }
  }
  return result;
}

Graph Graph::load_from_dot(const std::string& path, const IoConfig& io_config, const PrimitiveSet& prims) {
  DotGraph dg = parse_dot_file(path);
  insert_implicit_forks(dg);
  Graph g;
  g.memory_system = io_config.system;

  // --- Pass 1: classify every declared node, validate attrs per §4.1 -----
  std::unordered_map<std::string, size_t> name_to_idx;
  std::vector<Pending> pendings;
  pendings.reserve(dg.node_decls.size());

  for (auto& nd : dg.node_decls) {
    if (name_to_idx.count(nd.name)) {
      throw LoadError("duplicate node declaration '" + nd.name + "' (line " +
                       std::to_string(nd.line) + ")");
    }
    const std::string* type_attr = nd.attrs.find("opcode");
    if (!type_attr) throw LoadError("node '" + nd.name + "': missing required 'opcode' attribute");
    std::string type = to_lower(*type_attr);

    Pending p;
    p.decl = nd;
    if (type == "input") {
      p.kind = NodeKind::Source;
      p.file = resolve_io_file(nd.attrs, nd.name);
    } else if (type == "output") {
      p.kind = NodeKind::Sink;
      p.file = resolve_io_file(nd.attrs, nd.name);
      p.expect_count = parse_int_attr(nd.attrs, "expect_count", nd.name, 0, -1);
    } else if (type == "buffer") {
      // role=reg: the fabric's single-token elastic register rather than a
      // FIFO, so it takes the preset's `reg` implementation and reg_depth.
      const std::string* role = nd.attrs.find("role");
      bool is_reg = role && to_lower(*role) == "reg";
      if (role && !is_reg) {
        throw LoadError("buffer '" + nd.name + "': unknown role '" + *role + "' (only role=reg)");
      }
      p.kind = NodeKind::Buffer;
      p.depth = parse_int_attr(nd.attrs, "depth", nd.name, 1, is_reg ? prims.reg_depth : 1);
      p.initial = parse_hex32_attr(nd.attrs, "initial", nd.name);
      p.fifo_impl = is_reg ? prims.reg : prims.buffer;
    } else if (type == "fork") {
      p.kind = NodeKind::Fork;
      p.fork_impl = prims.fork;
    } else if (type == "const") {
      p.kind = NodeKind::Const;
      p.const_val = parse_uint32_decimal_attr(nd.attrs, "constVal", nd.name);
    } else if (type == "mem_load" || type == "mem_store") {
      // All parameters (address-generation dims, region, outstanding
      // depth, latency) come from --io-config, not DOT attributes -- see
      // io_config.h. Here we only record which kind this is; the actual
      // MemNodeConfig lookup (and the LoadError if --io-config has no
      // matching mem= entry for this node) happens at construction time
      // below, once we have both the Pending list and io_config in scope.
      p.kind = type == "mem_load" ? NodeKind::MemLoad : NodeKind::MemStore;
    } else if (type == "alu") {
      p.kind = NodeKind::Alu;
      const std::string* op = nd.attrs.find("op");
      if (!op) throw LoadError("alu node '" + nd.name + "': missing required 'op' attribute");
      p.op_info = find_op(*op);
      if (!p.op_info) throw LoadError("alu node '" + nd.name + "': unrecognized op '" + *op + "'");
      p.latency = parse_int_attr(nd.attrs, "latency", nd.name, 1,
                                 prims.latency_of(p.op_info->mnemonic, p.op_info->default_latency));
      p.fu_impl = prims.fu;
    } else if (type == "join") {
      throw LoadError("node '" + nd.name +
                       "': opcode=join is not a supported node type; binary/ternary ALU nodes "
                       "synchronize their own operands (see spec §2.4)");
    } else if (const OpInfo* op_info = find_op(type)) {
      // Implicit form, used by this project's DFG source toolchain: the
      // opcode *is* the instruction mnemonic directly (opcode=fadd), with
      // no separate "opcode=alu, op=fadd" wrapper. Equivalent to the
      // explicit alu form above -- just a second spelling of the same
      // NodeKind::Alu construction.
      p.kind = NodeKind::Alu;
      p.op_info = op_info;
      p.latency = parse_int_attr(nd.attrs, "latency", nd.name, 1,
                                 prims.latency_of(op_info->mnemonic, op_info->default_latency));
      p.fu_impl = prims.fu;
    } else {
      throw LoadError("node '" + nd.name + "': unrecognized opcode '" + type + "'");
    }
    if (const std::string* impl = nd.attrs.find("impl")) {
      std::string where = "node '" + nd.name + "' impl=";
      switch (p.kind) {
        case NodeKind::Buffer: p.fifo_impl = parse_fifo_impl(*impl, where); break;
        case NodeKind::Fork: p.fork_impl = parse_fork_impl(*impl, where); break;
        case NodeKind::Alu: p.fu_impl = parse_fu_impl(*impl, where); break;
        default:
          throw LoadError(where + ": only buffer, fork and alu nodes have selectable implementations");
      }
    }
    name_to_idx[nd.name] = pendings.size();
    pendings.push_back(std::move(p));
  }

  // --- Pass 2: resolve edges against declared nodes -----------------------
  size_t n = pendings.size();
  std::vector<std::vector<size_t>> out_edges(n);  // node idx -> list of edge indices
  std::vector<std::vector<size_t>> in_edges(n);
  for (size_t ei = 0; ei < dg.edge_decls.size(); ++ei) {
    auto& e = dg.edge_decls[ei];
    auto itf = name_to_idx.find(e.from);
    if (itf == name_to_idx.end()) {
      throw LoadError("edge references undeclared node '" + e.from + "' (line " +
                       std::to_string(e.line) + ")");
    }
    auto itt = name_to_idx.find(e.to);
    if (itt == name_to_idx.end()) {
      throw LoadError("edge references undeclared node '" + e.to + "' (line " +
                       std::to_string(e.line) + ")");
    }
    out_edges[itf->second].push_back(ei);
    in_edges[itt->second].push_back(ei);
  }

  // --- Structural fan-in/out validation (§3, §6.1) -------------------------
  // (out-degree > 1 on a non-fork node can no longer occur here: insert_
  // implicit_forks already rewrote every such case above.)
  for (size_t i = 0; i < n; ++i) {
    auto& p = pendings[i];
    size_t outdeg = out_edges[i].size();
    size_t indeg = in_edges[i].size();
    const std::string& name = p.decl.name;
    switch (p.kind) {
      case NodeKind::Source:
        if (indeg != 0) throw LoadError("input '" + name + "' must have 0 inbound edges, has " + std::to_string(indeg));
        if (outdeg != 1) throw LoadError("input '" + name + "' must have exactly 1 outbound edge, has " + std::to_string(outdeg));
        break;
      case NodeKind::Sink:
        if (indeg != 1) throw LoadError("output '" + name + "' must have exactly 1 inbound edge, has " + std::to_string(indeg));
        if (outdeg != 0) throw LoadError("output '" + name + "' must have 0 outbound edges, has " + std::to_string(outdeg));
        break;
      case NodeKind::Buffer:
        if (indeg != 1) throw LoadError("buffer '" + name + "' must have exactly 1 inbound edge, has " + std::to_string(indeg));
        if (outdeg != 1) throw LoadError("buffer '" + name + "' must have exactly 1 outbound edge, has " + std::to_string(outdeg));
        break;
      case NodeKind::Fork:
        if (indeg != 1) throw LoadError("fork '" + name + "' must have exactly 1 inbound edge, has " + std::to_string(indeg));
        // One branch is legal: a fabric's fork stage (e.g. a registered
        // switch-box input) exists whether or not this mapping multicasts.
        if (outdeg < 1) throw LoadError("fork '" + name + "' must have >= 1 outbound edge, has " + std::to_string(outdeg));
        break;
      case NodeKind::Const:
        if (indeg != 0) throw LoadError("const '" + name + "' must have 0 inbound edges, has " + std::to_string(indeg));
        if (outdeg != 1) throw LoadError("const '" + name + "' must have exactly 1 outbound edge, has " + std::to_string(outdeg));
        break;
      case NodeKind::MemLoad:
        if (indeg != 0) throw LoadError("mem_load '" + name + "' must have 0 inbound edges, has " + std::to_string(indeg));
        if (outdeg != 1) throw LoadError("mem_load '" + name + "' must have exactly 1 outbound edge, has " + std::to_string(outdeg));
        break;
      case NodeKind::MemStore:
        if (indeg != 1) throw LoadError("mem_store '" + name + "' must have exactly 1 inbound edge, has " + std::to_string(indeg));
        if (outdeg != 0) throw LoadError("mem_store '" + name + "' must have 0 outbound edges, has " + std::to_string(outdeg));
        break;
      case NodeKind::Alu: {
        int arity = p.op_info->arity;
        if (static_cast<int>(indeg) != arity) {
          throw LoadError("alu '" + name + "' (op=" + p.op_info->mnemonic + ", arity " +
                           std::to_string(arity) + ") must have " + std::to_string(arity) +
                           " inbound edge(s), has " + std::to_string(indeg));
        }
        if (outdeg != 1) throw LoadError("alu '" + name + "' must have exactly 1 outbound edge, has " + std::to_string(outdeg));
        break;
      }
    }
  }

  // --- operand/port attribute validation, generalized to arity >= 2 --------
  // Resolves each multi-operand alu node's inbound edges to a 0-based
  // operand slot (edge_slot), by rank rather than by literal key value --
  // this handles both port=a/b/c (already contiguous from 0) and this
  // project's DFG source toolchain's operand=inN (e.g. {in0,in2} for a
  // binary op, skipping in1) uniformly, with no per-opcode special-casing.
  std::unordered_map<size_t, int> edge_slot;
  for (size_t i = 0; i < n; ++i) {
    auto& p = pendings[i];
    if (p.kind == NodeKind::Alu && p.op_info->arity >= 2) {
      int arity = p.op_info->arity;
      std::vector<std::pair<int, size_t>> keyed;
      for (size_t ei : in_edges[i]) {
        auto& e = dg.edge_decls[ei];
        std::string desc = e.from + " -> " + e.to;
        auto key = edge_operand_key(e.attrs, desc);
        if (!key) {
          throw LoadError("alu '" + p.decl.name + "' (op=" + p.op_info->mnemonic +
                           "): inbound edge from '" + e.from +
                           "' is missing a 'port' or 'operand' attribute to disambiguate "
                           "operand order");
        }
        keyed.push_back({*key, ei});
      }
      std::sort(keyed.begin(), keyed.end());
      for (size_t k = 1; k < keyed.size(); ++k) {
        if (keyed[k].first == keyed[k - 1].first) {
          throw LoadError("alu '" + p.decl.name + "': two inbound edges specify the same "
                           "operand slot");
        }
      }
      if (static_cast<int>(keyed.size()) != arity) {
        throw LoadError("alu '" + p.decl.name + "' (op=" + p.op_info->mnemonic + ", arity " +
                         std::to_string(arity) + "): expected " + std::to_string(arity) +
                         " distinct operand slots, got " + std::to_string(keyed.size()));
      }
      for (int slot = 0; slot < arity; ++slot) edge_slot[keyed[slot].second] = slot;
    }
    // Unary alu / buffer / fork / sink edges: a stray port=/operand=
    // attribute is tolerated and ignored (some generators annotate edges
    // uniformly even where there's no ambiguity to resolve).
  }

  // --- Construct the actual Node objects -----------------------------------
  std::vector<Node*> raw(n, nullptr);
  for (size_t i = 0; i < n; ++i) {
    auto& p = pendings[i];
    std::unique_ptr<Node> node;
    switch (p.kind) {
      case NodeKind::Source: {
        auto values = load_hex_file(p.file, p.decl.name);
        if (values.empty()) {
          std::cerr << "warning: input '" << p.decl.name << "' file '" << p.file
                     << "' has 0 values; it will never produce output\n";
        }
        RateConfig rate;
        auto cfg_it = io_config.nodes.find(p.decl.name);
        if (cfg_it != io_config.nodes.end() && cfg_it->second.rate) rate = *cfg_it->second.rate;
        auto sp = std::make_unique<SourceNode>(p.decl.name, std::move(values), rate);
        raw[i] = sp.get();
        g.sources.push_back(sp.get());
        node = std::move(sp);
        break;
      }
      case NodeKind::Sink: {
        RateConfig rate;
        auto cfg_it = io_config.nodes.find(p.decl.name);
        if (cfg_it != io_config.nodes.end() && cfg_it->second.rate) rate = *cfg_it->second.rate;
        auto sp = std::make_unique<SinkNode>(p.decl.name, p.file, p.expect_count, rate);
        raw[i] = sp.get();
        g.sinks.push_back(sp.get());
        node = std::move(sp);
        break;
      }
      case NodeKind::Buffer: {
        auto bp = std::make_unique<BufferNode>(p.decl.name, p.depth, p.initial, p.fifo_impl);
        raw[i] = bp.get();
        node = std::move(bp);
        break;
      }
      case NodeKind::Fork: {
        auto fp = std::make_unique<ForkNode>(p.decl.name, static_cast<int>(out_edges[i].size()), p.fork_impl);
        raw[i] = fp.get();
        node = std::move(fp);
        break;
      }
      case NodeKind::Const: {
        auto cn = std::make_unique<ConstNode>(p.decl.name, p.const_val);
        raw[i] = cn.get();
        node = std::move(cn);
        break;
      }
      case NodeKind::Alu: {
        auto ap = std::make_unique<AluNode>(p.decl.name, p.op_info->op, p.op_info->arity, p.latency, p.fu_impl);
        raw[i] = ap.get();
        node = std::move(ap);
        break;
      }
      case NodeKind::MemLoad: {
        auto cfg_it = io_config.nodes.find(p.decl.name);
        if (cfg_it == io_config.nodes.end() || !cfg_it->second.mem) {
          throw LoadError("node '" + p.decl.name +
                           "' has opcode=mem_load but --io-config has no matching mem= entry for it");
        }
        const MemNodeConfig& mc = *cfg_it->second.mem;
        if (mc.dir != MemNodeConfig::Dir::Load) {
          throw LoadError("node '" + p.decl.name +
                           "' has opcode=mem_load but --io-config's entry for it says mem=store");
        }
        RateConfig rate = cfg_it->second.rate.value_or(RateConfig{});
        AddressGenerator ag(mc.x, mc.y, mc.z, mc.base);
        MemoryRegion* region = get_or_create_region(g, mc.region, io_config);
        IMemoryTimingModel* timing_model = resolve_timing_model(g, mc, region);
        auto mp = std::make_unique<MemLoadNode>(p.decl.name, ag, region, mc.max_outstanding,
                                                 timing_model, rate);
        raw[i] = mp.get();
        g.mem_loads.push_back(mp.get());
        node = std::move(mp);
        break;
      }
      case NodeKind::MemStore: {
        auto cfg_it = io_config.nodes.find(p.decl.name);
        if (cfg_it == io_config.nodes.end() || !cfg_it->second.mem) {
          throw LoadError("node '" + p.decl.name +
                           "' has opcode=mem_store but --io-config has no matching mem= entry for it");
        }
        const MemNodeConfig& mc = *cfg_it->second.mem;
        if (mc.dir != MemNodeConfig::Dir::Store) {
          throw LoadError("node '" + p.decl.name +
                           "' has opcode=mem_store but --io-config's entry for it says mem=load");
        }
        RateConfig rate = cfg_it->second.rate.value_or(RateConfig{});
        AddressGenerator ag(mc.x, mc.y, mc.z, mc.base);
        MemoryRegion* region = get_or_create_region(g, mc.region, io_config);
        IMemoryTimingModel* timing_model = resolve_timing_model(g, mc, region);
        auto mp = std::make_unique<MemStoreNode>(p.decl.name, ag, region, timing_model, rate, mc.accumulate);
        raw[i] = mp.get();
        g.mem_stores.push_back(mp.get());
        node = std::move(mp);
        break;
      }
    }
    g.nodes.push_back(std::move(node));
  }

  // --- Wire edges: connect each edge's producer output Channel to the -----
  // --- consumer's matching input pointer. ----------------------------------
  std::vector<int> next_out_index(n, 0);
  for (size_t i = 0; i < n; ++i) {
    for (size_t ei : out_edges[i]) {
      auto& e = dg.edge_decls[ei];
      Node* producer = raw[i];
      int out_idx = (pendings[i].kind == NodeKind::Fork) ? next_out_index[i]++ : 0;
      Channel* ch = &producer->outputs_mut()[out_idx];

      size_t to_idx = name_to_idx[e.to];
      Node* consumer = raw[to_idx];
      auto& cp = pendings[to_idx];
      switch (cp.kind) {
        case NodeKind::Sink:
          static_cast<SinkNode*>(consumer)->set_input(ch);
          break;
        case NodeKind::Buffer:
          static_cast<BufferNode*>(consumer)->set_input(ch);
          break;
        case NodeKind::Fork:
          static_cast<ForkNode*>(consumer)->set_input(ch);
          break;
        case NodeKind::Alu: {
          AluNode* an = static_cast<AluNode*>(consumer);
          if (cp.op_info->arity == 1) {
            an->set_input(0, ch);
          } else {
            an->set_input(edge_slot.at(ei), ch);
          }
          break;
        }
        case NodeKind::MemStore:
          static_cast<MemStoreNode*>(consumer)->set_input(ch);
          break;
        case NodeKind::Source:
          throw LoadError("internal error: input node cannot be an edge target");
        case NodeKind::Const:
          throw LoadError("internal error: const node cannot be an edge target");
        case NodeKind::MemLoad:
          throw LoadError("internal error: mem_load node cannot be an edge target");
      }
    }
  }

  // --- Combinational-loop check (§6.2) + Phase-A topo order (§5), shared --
  // --- with every other DOT-dialect loader (topology.h). ------------------
  {
    std::vector<std::vector<Node*>> adjacency(n);
    for (size_t i = 0; i < n; ++i) {
      for (size_t ei : out_edges[i]) adjacency[i].push_back(raw[name_to_idx[dg.edge_decls[ei].to]]);
    }
    g.topo_order = validate_and_order_topology(raw, adjacency);
  }
  g.mark_const_fed();
  {
    std::vector<std::string> io_names;
    for (const auto& p : pendings) {
      if (p.kind == NodeKind::Source || p.kind == NodeKind::Sink || p.kind == NodeKind::MemLoad ||
          p.kind == NodeKind::MemStore) {
        io_names.push_back(p.decl.name);
      }
    }
    warn_unmatched_io_config(io_config, io_names);
  }

  return g;
}

void Graph::mark_const_fed() {
  std::unordered_map<const Channel*, size_t> producer_of;
  for (size_t i = 0; i < nodes.size(); ++i) {
    for (const Channel& c : nodes[i]->outputs_view()) producer_of[&c] = i;
  }
  const_fed.assign(nodes.size(), false);
  // Least fixpoint from all-false: a feedback loop can't mark itself, so
  // nodes on loops stay unmarked (conservative: still drain-checked).
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t i = 0; i < nodes.size(); ++i) {
      if (const_fed[i]) continue;
      auto ins = nodes[i]->input_ports();
      if (ins.empty()) continue;
      bool all = true;
      for (const auto& port : ins) {
        auto it = port.second ? producer_of.find(port.second) : producer_of.end();
        if (it == producer_of.end() ||
            !(dynamic_cast<const ConstNode*>(nodes[it->second].get()) || const_fed[it->second])) {
          all = false;
          break;
        }
      }
      if (all) const_fed[i] = changed = true;
    }
  }
}
