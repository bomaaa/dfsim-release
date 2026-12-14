#pragma once
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#include "memory_system.h"
#include "primitives.h"

// Program mode (`dfsim --program prog.txt --system system.txt`): a host
// program as a list of commands, executed against one persistent
// MemorySystem on one clock -- kernel launches on the CGRA (one at a
// time, in program order) and DMA transfers (on any number of engines,
// each in program order), overlapping wherever their dependencies allow.
// Meant to be written by a runtime script (scripts/cgraexp/program.py)
// rather than by hand. One command per line, `#` comments:
//
//   dma_engine <name> [chunk=<bytes, default 64>] [lines=<chunks in flight, default 16>]
//                     [rate=<chunks started per cycle, default 1>]
//   dma <id> engine=<name> src=<region>:<addr> dst=<region>:<addr> bytes=<row bytes>
//            [rows=<n, default 1>] [src_pitch=<bytes>] [dst_pitch=<bytes>] [after=<id>,...]
//   run <id> graph=<dot> [orig=<raw dfg>] io=<io config> [setup=<cycles>] [after=<id>,...]
//
// A DMA starts once every command named in after= has completed and the
// DMAs before it on its engine have issued all their chunks. A run's setup
// starts as soon as the CGRA is free (the previous run drained: one kernel
// at a time, in program order), and the kernel itself once setup has
// elapsed and every command in after= has completed, so reconfiguration
// overlaps waiting for data. after= may only name earlier commands.
//
// DMA: copies `rows` rows of `bytes` bytes, row r from src + r*src_pitch
// to dst + r*dst_pitch (pitches default to bytes). Each row is cut into
// chunks at src addresses that are multiples of `chunk` (set it to the
// DRAM transaction size). A chunk is read from its source, then copied
// (functionally, at that moment) and written to its destination. Access
// by region kind: timing=ramulator -- one request per chunk on read, one
// per destination line (of `chunk` bytes) touched on write, through the
// region's own model (bypassing caches); timing=spm -- one request per
// word, competing with the tiles for banks; timing=fixed -- instant. A
// DMA completes when all its chunks are written (posted writes accepted).
//
// run: loads the graph (mapped if orig= is given) with the io file's mem=
// nodes bound to the system's regions and caches, and steps it until it
// drains; `setup` is its reconfiguration time (constants, routes).
// The memory system is ticked every cycle whether or not a kernel runs.
struct ProgramOptions {
  uint64_t max_cycles = 100000000ULL;
  int fifo_depth = 2;
  bool keep_wires = false;
  std::string fu_config_path;
  PrimitiveSet primitives;  // --primitives, for every kernel launch
};

struct CommandTiming {
  std::string id, kind;      // kind: "dma" or "run"
  uint64_t ready = 0;        // dma: dependencies met and its engine reached it; run: setup began
  uint64_t start = 0;        // dma: first chunk started; run: kernel began (setup done, dependencies met)
  uint64_t end = 0;          // cycle after it completed
  uint64_t bytes = 0;        // dma only
};

struct ProgramResult {
  bool completed = false;    // false: --max-cycles reached
  uint64_t cycles = 0;
  std::vector<CommandTiming> commands;
};

// Throws LoadError on a malformed program or any graph/io file that fails
// to load (at the cycle the launch starts).
ProgramResult run_program(const std::string& program_path, MemorySystem& system, const ProgramOptions& options,
                          std::ostream& log);
