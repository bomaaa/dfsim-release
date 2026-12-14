#include "program.h"

#include <algorithm>
#include <fstream>
#include <list>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "errors.h"
#include "graph.h"
#include "simulator.h"

namespace {

struct Command {
  enum class Kind { Dma, Run } kind;
  std::string id;
  std::vector<size_t> deps;
  bool done = false;
  CommandTiming timing;
  // dma
  size_t engine = 0;
  std::string src_region, dst_region;
  uint32_t src = 0, dst = 0, bytes = 0, rows = 1, src_pitch = 0, dst_pitch = 0;
  uint64_t chunks_left = 0;
  bool all_issued = false;
  // run
  std::string graph, orig, io;
  uint64_t setup = 0;
};

struct Chunk {
  size_t cmd = 0;
  uint32_t src = 0, dst = 0, bytes = 0;
  bool reading = true;
  uint32_t next_read = 0;   // spm source: next word offset to request
  uint32_t reads_pending = 0;
  std::vector<uint32_t> writes;  // destination requests still to issue
  size_t next_write = 0;
  bool done = false;
};

struct Engine {
  std::string name;
  uint32_t chunk = 64, lines = 16, rate = 1;
  std::vector<size_t> queue;  // its dma commands, in program order
  size_t next = 0;            // queue[next] is the command issuing chunks
  uint32_t row = 0, off = 0;  // position in queue[next]
  bool front_ready = false;
  std::list<Chunk> active;
  uint64_t chunks = 0, bytes = 0;
};

std::unordered_map<std::string, std::string> parse_kv(std::istringstream& iss) {
  std::unordered_map<std::string, std::string> kv;
  std::string tok;
  while (iss >> tok) {
    const size_t eq = tok.find('=');
    if (eq == std::string::npos) throw std::runtime_error("expected key=value, got '" + tok + "'");
    if (!kv.emplace(tok.substr(0, eq), tok.substr(eq + 1)).second) {
      throw std::runtime_error("duplicate key '" + tok.substr(0, eq) + "'");
    }
  }
  return kv;
}

uint64_t parse_num(const std::string& s, const std::string& key) {
  try {
    size_t idx = 0;
    const unsigned long long v = std::stoull(s, &idx, 0);
    if (idx != s.size()) throw std::invalid_argument("trailing");
    return v;
  } catch (const std::exception&) {
    throw std::runtime_error("'" + key + "=" + s + "' must be an unsigned integer");
  }
}

uint32_t parse_u32(const std::string& s, const std::string& key) {
  const uint64_t v = parse_num(s, key);
  if (v > 0xFFFFFFFFULL) throw std::runtime_error("'" + key + "' exceeds 32 bits");
  return static_cast<uint32_t>(v);
}

std::pair<std::string, uint32_t> parse_location(const std::string& s, const std::string& key) {
  const size_t colon = s.rfind(':');
  if (colon == std::string::npos || colon == 0) throw std::runtime_error("'" + key + "' must be <region>:<addr>");
  return {s.substr(0, colon), parse_u32(s.substr(colon + 1), key)};
}

void check_keys(const std::unordered_map<std::string, std::string>& kv, const std::unordered_set<std::string>& allowed,
                const char* what) {
  for (auto& [k, v] : kv)
    if (!allowed.count(k)) throw std::runtime_error("unrecognized key '" + k + "' on a " + what + " line");
}

class Runner {
 public:
  Runner(const std::string& path, MemorySystem& system, const ProgramOptions& options)
      : system_(system), options_(options) {
    parse(path);
  }

  ProgramResult run(std::ostream& log);

 private:
  void parse(const std::string& path);
  bool deps_done(const Command& c) const {
    return std::all_of(c.deps.begin(), c.deps.end(), [&](size_t d) { return commands_[d].done; });
  }
  void step_engine(Engine& e, uint64_t cycle);
  void advance(Chunk& ch, Engine& e, uint64_t cycle);
  bool start_chunk(Engine& e, uint64_t cycle);
  void step_cgra(uint64_t cycle);
  IMemoryTimingModel* model(const std::string& region) { return system_.region(region)->shared_timing(); }
  RegionConfig::Timing kind(const std::string& region) const { return system_.timing_of(region); }

  MemorySystem& system_;
  ProgramOptions options_;
  std::vector<Command> commands_;
  std::vector<Engine> engines_;
  std::vector<size_t> runs_;  // run commands, in program order
  size_t next_run_ = 0;
  enum class Cgra { Idle, Setup, Running } cgra_ = Cgra::Idle;
  uint64_t start_at_ = 0;
  std::unique_ptr<Graph> graph_;
  Simulator sim_;
};

void Runner::parse(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw LoadError("--program: cannot open '" + path + "' for reading");
  std::unordered_map<std::string, size_t> ids, engine_ids;
  std::string raw;
  int lineno = 0;
  while (std::getline(in, raw)) {
    lineno++;
    std::istringstream iss(raw.substr(0, raw.find('#')));
    std::string word;
    if (!(iss >> word)) continue;
    try {
      if (word == "dma_engine") {
        Engine e;
        if (!(iss >> e.name)) throw std::runtime_error("dma_engine needs a name");
        auto kv = parse_kv(iss);
        check_keys(kv, {"chunk", "lines", "rate"}, "dma_engine");
        if (kv.count("chunk")) e.chunk = parse_u32(kv.at("chunk"), "chunk");
        if (kv.count("lines")) e.lines = parse_u32(kv.at("lines"), "lines");
        if (kv.count("rate")) e.rate = parse_u32(kv.at("rate"), "rate");
        if (e.chunk < 4 || (e.chunk & (e.chunk - 1)) || !e.lines || !e.rate) {
          throw std::runtime_error("chunk must be a power of two >= 4; lines and rate must be positive");
        }
        if (!engine_ids.emplace(e.name, engines_.size()).second) {
          throw std::runtime_error("duplicate dma_engine '" + e.name + "'");
        }
        engines_.push_back(e);
        continue;
      }
      Command c;
      if (!(iss >> c.id)) throw std::runtime_error("'" + word + "' needs a command id");
      if (ids.count(c.id)) throw std::runtime_error("duplicate command id '" + c.id + "'");
      auto kv = parse_kv(iss);
      if (kv.count("after")) {
        std::stringstream deps(kv.at("after"));
        std::string d;
        while (std::getline(deps, d, ',')) {
          auto it = ids.find(d);
          if (it == ids.end()) throw std::runtime_error("after= names '" + d + "', not an earlier command");
          c.deps.push_back(it->second);
        }
      }
      if (word == "dma") {
        check_keys(kv, {"engine", "src", "dst", "bytes", "rows", "src_pitch", "dst_pitch", "after"}, "dma");
        for (const char* k : {"engine", "src", "dst", "bytes"})
          if (!kv.count(k)) throw std::runtime_error(std::string("dma requires '") + k + "='");
        c.kind = Command::Kind::Dma;
        auto e = engine_ids.find(kv.at("engine"));
        if (e == engine_ids.end()) throw std::runtime_error("dma names engine '" + kv.at("engine") + "', not declared");
        c.engine = e->second;
        std::tie(c.src_region, c.src) = parse_location(kv.at("src"), "src");
        std::tie(c.dst_region, c.dst) = parse_location(kv.at("dst"), "dst");
        system_.region(c.src_region);
        system_.region(c.dst_region);
        c.bytes = parse_u32(kv.at("bytes"), "bytes");
        if (kv.count("rows")) c.rows = parse_u32(kv.at("rows"), "rows");
        c.src_pitch = kv.count("src_pitch") ? parse_u32(kv.at("src_pitch"), "src_pitch") : c.bytes;
        c.dst_pitch = kv.count("dst_pitch") ? parse_u32(kv.at("dst_pitch"), "dst_pitch") : c.bytes;
        if ((c.src | c.dst | c.bytes | c.src_pitch | c.dst_pitch) % 4) {
          throw std::runtime_error("dma addresses, bytes and pitches must be multiples of 4");
        }
        c.timing.bytes = uint64_t{c.bytes} * c.rows;
        engines_[c.engine].queue.push_back(commands_.size());
      } else if (word == "run") {
        check_keys(kv, {"graph", "orig", "io", "setup", "after"}, "run");
        if (!kv.count("graph") || !kv.count("io")) throw std::runtime_error("run requires 'graph=' and 'io='");
        c.kind = Command::Kind::Run;
        c.graph = kv.at("graph");
        c.io = kv.at("io");
        if (kv.count("orig")) c.orig = kv.at("orig");
        if (kv.count("setup")) c.setup = parse_num(kv.at("setup"), "setup");
        runs_.push_back(commands_.size());
      } else {
        throw std::runtime_error("unrecognized command '" + word + "' (expected dma_engine, dma or run)");
      }
      c.timing.id = c.id;
      c.timing.kind = word;
      ids.emplace(c.id, commands_.size());
      commands_.push_back(std::move(c));
    } catch (const LoadError&) {
      throw;
    } catch (const std::exception& e) {
      throw LoadError("--program '" + path + "': line " + std::to_string(lineno) + ": " + e.what());
    }
  }
}

// Moves a chunk along: requests its remaining source words (spm), copies
// it once every read is back, then issues its destination writes.
void Runner::advance(Chunk& ch, Engine& e, uint64_t cycle) {
  Command& c = commands_[ch.cmd];
  if (ch.reading) {
    if (kind(c.src_region) == RegionConfig::Timing::Spm) {
      IMemoryTimingModel* m = model(c.src_region);
      while (ch.next_read < ch.bytes &&
             m->try_issue_read(ch.src + ch.next_read, [&ch] { ch.reads_pending--; })) {
        ch.reads_pending++;
        ch.next_read += 4;
      }
    }
    if (ch.next_read < ch.bytes || ch.reads_pending) return;
    MemoryRegion* src = system_.region(c.src_region);
    MemoryRegion* dst = system_.region(c.dst_region);
    for (uint32_t i = 0; i < ch.bytes; i += 4) dst->write32(ch.dst + i, src->read32(ch.src + i));
    ch.reading = false;
    switch (kind(c.dst_region)) {
      case RegionConfig::Timing::Ramulator:
        for (uint32_t line = ch.dst & ~(e.chunk - 1); line < ch.dst + ch.bytes; line += e.chunk) ch.writes.push_back(line);
        break;
      case RegionConfig::Timing::Spm:
        for (uint32_t i = 0; i < ch.bytes; i += 4) ch.writes.push_back(ch.dst + i);
        break;
      case RegionConfig::Timing::Fixed:
        break;
    }
  }
  if (!ch.writes.empty()) {
    IMemoryTimingModel* m = model(c.dst_region);
    while (ch.next_write < ch.writes.size() && m->try_issue_write(ch.writes[ch.next_write])) ch.next_write++;
    if (ch.next_write < ch.writes.size()) return;
  }
  ch.done = true;
  if (--c.chunks_left == 0 && c.all_issued) {
    c.done = true;
    c.timing.end = cycle + 1;
  }
}

// Starts the next chunk of the engine's issuing command; false if none
// can start this cycle (nothing ready, or the source refused the read).
bool Runner::start_chunk(Engine& e, uint64_t cycle) {
  while (e.next < e.queue.size()) {
    Command& c = commands_[e.queue[e.next]];
    if (!e.front_ready) {
      if (!deps_done(c)) return false;
      e.front_ready = true;
      c.timing.ready = cycle;
    }
    if (c.bytes == 0 || c.rows == 0) {  // empty transfer: done at once
      c.all_issued = c.done = true;
      c.timing.start = cycle;
      c.timing.end = cycle + 1;
      e.next++, e.row = e.off = 0, e.front_ready = false;
      continue;
    }
    const uint32_t a = c.src + e.row * c.src_pitch + e.off;
    const uint32_t d = c.dst + e.row * c.dst_pitch + e.off;
    const uint32_t n = std::min(c.bytes - e.off, e.chunk - (a % e.chunk));
    e.active.emplace_back();
    Chunk& ch = e.active.back();
    ch.cmd = e.queue[e.next];
    ch.src = a;
    ch.dst = d;
    ch.bytes = n;
    if (kind(c.src_region) == RegionConfig::Timing::Ramulator) {
      ch.next_read = n;  // one request covers the chunk
      ch.reads_pending = 1;
      if (!model(c.src_region)->try_issue_read(a, [&ch] { ch.reads_pending--; })) {
        e.active.pop_back();
        return false;
      }
    } else if (kind(c.src_region) == RegionConfig::Timing::Fixed) {
      ch.next_read = n;
    }
    if (e.row == 0 && e.off == 0) c.timing.start = cycle;
    c.chunks_left++;
    e.chunks++;
    e.bytes += n;
    e.off += n;
    if (e.off == c.bytes) e.off = 0, e.row++;
    if (e.row == c.rows) {
      c.all_issued = true;
      e.next++, e.row = 0, e.front_ready = false;
    }
    advance(ch, e, cycle);
    return true;
  }
  return false;
}

void Runner::step_engine(Engine& e, uint64_t cycle) {
  for (Chunk& ch : e.active) advance(ch, e, cycle);
  e.active.remove_if([](const Chunk& ch) { return ch.done; });
  for (uint32_t started = 0; started < e.rate && e.active.size() < e.lines; ++started) {
    if (!start_chunk(e, cycle)) break;
    e.active.remove_if([](const Chunk& ch) { return ch.done; });
  }
}

void Runner::step_cgra(uint64_t cycle) {
  if (cgra_ == Cgra::Idle) {
    // Reconfiguration needs only the CGRA, not the launch's data: it
    // starts as soon as the previous launch has drained.
    if (next_run_ >= runs_.size()) return;
    Command& c = commands_[runs_[next_run_]];
    c.timing.ready = cycle;
    start_at_ = cycle + c.setup;
    cgra_ = Cgra::Setup;
  }
  Command& c = commands_[runs_[next_run_]];
  if (cgra_ == Cgra::Setup) {
    if (cycle < start_at_ || !deps_done(c)) return;
    IoConfig io = load_io_config(c.io, 0, false, &system_.config);
    io.system = &system_;
    graph_ = std::make_unique<Graph>(
        c.orig.empty() ? Graph::load_from_dot(c.graph, io, options_.primitives)
                       : Graph::load_from_mapped_dot(c.graph, c.orig, options_.fifo_depth, options_.keep_wires,
                                                     options_.fu_config_path, io, options_.primitives));
    c.timing.start = cycle;
    cgra_ = Cgra::Running;
  }
  if (sim_.step(*graph_, cycle)) {
    c.done = true;
    c.timing.end = cycle + 1;
    graph_.reset();
    cgra_ = Cgra::Idle;
    next_run_++;
  }
}

ProgramResult Runner::run(std::ostream& log) {
  ProgramResult result;
  uint64_t cycle = 0;
  auto all_done = [&] { return std::all_of(commands_.begin(), commands_.end(), [](const Command& c) { return c.done; }); };
  while (!all_done()) {
    if (cycle >= options_.max_cycles) {
      log << "program did not complete within --max-cycles=" << options_.max_cycles << "; pending:";
      for (auto& c : commands_)
        if (!c.done) log << " " << c.id;
      log << "\n";
      result.cycles = cycle;
      for (auto& c : commands_) result.commands.push_back(c.timing);
      return result;
    }
    system_.tick(cycle);
    for (Engine& e : engines_) step_engine(e, cycle);
    step_cgra(cycle);
    cycle++;
  }
  result.completed = true;
  result.cycles = cycle;
  for (auto& c : commands_) result.commands.push_back(c.timing);
  for (auto& e : engines_) log << "DMA engine " << e.name << ": " << e.chunks << " chunks, " << e.bytes << " bytes\n";
  return result;
}

}  // namespace

ProgramResult run_program(const std::string& program_path, MemorySystem& system, const ProgramOptions& options,
                          std::ostream& log) {
  Runner runner(program_path, system, options);
  return runner.run(log);
}
