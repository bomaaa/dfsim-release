#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "errors.h"
#include "graph.h"
#include "io_config.h"
#include "mem_image.h"
#include "memory_system.h"
#include "program.h"
#include "random_input.h"
#include "simulator.h"
#include "stats.h"
#include "trace.h"
#include "trace_csv.h"
#include "trace_vcd.h"

namespace {

void print_usage() {
  std::cerr
      << "Usage: dfsim --graph <path.dot> [--max-cycles N] [--trace out.csv] [--vcd out.vcd]\n"
         "             [--random-inputs N [--seed S]] [--stats] [--stats-out out.csv]\n"
         "             [--io-config path] [--mem-init region=path]... [--mem-dump region=path]...\n"
         "             [--primitives preset|file] [--verbose] [--quiet]\n"
         "       dfsim --graph <mapped.dot> --mapped --orig-graph <raw.dot>\n"
         "             [--fifo-depth N] [--keep-wires] [--fu-config path] [--max-cycles N]\n"
         "             [--primitives preset|file]\n"
         "             [--trace out.csv] [--vcd out.vcd] [--random-inputs N [--seed S]]\n"
         "             [--stats] [--stats-out out.csv]\n"
         "             [--io-config path] [--mem-init region=path]... [--mem-dump region=path]...\n"
         "             [--verbose] [--quiet]\n"
         "       dfsim --program <prog.txt> --system <system.txt> [--program-out timeline.csv]\n"
         "             [--mem-init region=path]... [--mem-dump region=path]... [--max-cycles N]\n"
         "             [--fifo-depth N] [--keep-wires] [--fu-config path] [--stats] [--quiet]\n"
         "             [--primitives preset|file]\n"
         "  --primitives: implementation of each primitive role (see src/primitives.h);\n"
         "    built-in presets: dfsim (default), cgrame-riken-batch, cgrame-vanilla,\n"
         "    chigra; or a preset file.\n";
}

// Splits "region=path" on the first '=' for --mem-init/--mem-dump. Exits
// (CLI-argument-error style, matching next_arg's own std::exit(1) --
// these are parsed before any graph/LoadError-handling try block begins)
// if there's no '=' at all.
std::pair<std::string, std::string> split_region_path(const std::string& spec, const char* flag) {
  size_t eq = spec.find('=');
  if (eq == std::string::npos) {
    std::cerr << flag << " expects 'region=path', got '" << spec << "'\n";
    std::exit(1);
  }
  return {spec.substr(0, eq), spec.substr(eq + 1)};
}

}  // namespace

int main(int argc, char** argv) {
  std::string graph_path;
  std::string program_path, system_path, program_out_path;
  uint64_t max_cycles = 10000000ULL;  // generous but finite default (§6.3)
  std::string trace_path;
  bool have_trace = false;
  std::string vcd_path;
  bool have_vcd = false;
  bool verbose = false;
  bool quiet = false;
  uint64_t random_input_count = 0;
  bool have_random_inputs = false;
  uint64_t seed = 0;
  bool have_seed = false;
  bool mapped = false;
  std::string orig_graph_path;
  int fifo_depth = 2;  // "if unspecified, consider them 2-depth FIFOs"
  bool keep_wires = false;
  std::string fu_config_path;
  std::string primitives_spec = "dfsim";
  bool have_stats = false;
  std::string stats_out_path;
  bool have_stats_out = false;
  std::string io_config_path;
  bool have_io_config = false;
  std::vector<std::pair<std::string, std::string>> mem_init_specs;  // (region, path)
  std::vector<std::pair<std::string, std::string>> mem_dump_specs;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next_arg = [&](const char* flag) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "missing value for " << flag << "\n";
        std::exit(1);
      }
      return argv[++i];
    };
    if (a == "--graph") {
      graph_path = next_arg("--graph");
    } else if (a == "--program") {
      program_path = next_arg("--program");
    } else if (a == "--system") {
      system_path = next_arg("--system");
    } else if (a == "--program-out") {
      program_out_path = next_arg("--program-out");
    } else if (a == "--max-cycles") {
      max_cycles = std::stoull(next_arg("--max-cycles"));
    } else if (a == "--trace") {
      trace_path = next_arg("--trace");
      have_trace = true;
    } else if (a == "--vcd") {
      vcd_path = next_arg("--vcd");
      have_vcd = true;
    } else if (a == "--random-inputs") {
      random_input_count = std::stoull(next_arg("--random-inputs"));
      have_random_inputs = true;
    } else if (a == "--seed") {
      seed = std::stoull(next_arg("--seed"));
      have_seed = true;
    } else if (a == "--mapped") {
      mapped = true;
    } else if (a == "--orig-graph") {
      orig_graph_path = next_arg("--orig-graph");
    } else if (a == "--fifo-depth") {
      fifo_depth = std::stoi(next_arg("--fifo-depth"));
    } else if (a == "--keep-wires") {
      keep_wires = true;
    } else if (a == "--fu-config") {
      fu_config_path = next_arg("--fu-config");
    } else if (a == "--primitives") {
      primitives_spec = next_arg("--primitives");
    } else if (a == "--stats") {
      have_stats = true;
    } else if (a == "--stats-out") {
      stats_out_path = next_arg("--stats-out");
      have_stats_out = true;
    } else if (a == "--io-config") {
      io_config_path = next_arg("--io-config");
      have_io_config = true;
    } else if (a == "--mem-init") {
      mem_init_specs.push_back(split_region_path(next_arg("--mem-init"), "--mem-init"));
    } else if (a == "--mem-dump") {
      mem_dump_specs.push_back(split_region_path(next_arg("--mem-dump"), "--mem-dump"));
    } else if (a == "--verbose") {
      verbose = true;
    } else if (a == "--quiet") {
      quiet = true;
    } else if (a == "--help" || a == "-h") {
      print_usage();
      return 0;
    } else {
      std::cerr << "unknown argument: " << a << "\n";
      print_usage();
      return 1;
    }
  }

  if (!program_path.empty() || !system_path.empty()) {
    if (program_path.empty() || system_path.empty()) {
      std::cerr << "error: --program and --system go together\n";
      return 1;
    }
    if (!graph_path.empty() || have_io_config || mapped || have_random_inputs || have_trace || have_vcd ||
        have_stats_out) {
      std::cerr << "error: --program takes its graphs and io files from the program; --graph, --io-config,\n"
                   "--mapped, --random-inputs, --trace, --vcd and --stats-out do not apply\n";
      return 1;
    }
    try {
      MemorySystem system(load_io_config(system_path, seed, have_seed));
      for (auto& [region_name, path] : mem_init_specs) load_mem_image(path, *system.region(region_name));
      ProgramOptions options;
      options.max_cycles = max_cycles;
      options.fifo_depth = fifo_depth;
      options.keep_wires = keep_wires;
      options.fu_config_path = fu_config_path;
      options.primitives = load_primitive_set(primitives_spec);
      ProgramResult result = run_program(program_path, system, options, std::cerr);
      if (have_stats) system.describe(std::cout);
      for (auto& [region_name, path] : mem_dump_specs) dump_mem_image(path, *system.region(region_name));
      if (!program_out_path.empty()) {
        std::ofstream out(program_out_path);
        out << "id,kind,ready,start,end,bytes\n";
        for (auto& c : result.commands)
          out << c.id << "," << c.kind << "," << c.ready << "," << c.start << "," << c.end << "," << c.bytes << "\n";
      }
      std::cout << "program: " << result.commands.size() << " commands cycles=" << result.cycles << "\n";
      return result.completed ? 0 : 2;
    } catch (const LoadError& e) {
      std::cerr << "load error: " << e.what() << "\n";
      return 1;
    } catch (const std::exception& e) {
      std::cerr << "internal error: " << e.what() << "\n";
      return 3;
    }
  }

  if (graph_path.empty()) {
    std::cerr << "error: --graph is required\n";
    print_usage();
    return 1;
  }
  if (mapped && orig_graph_path.empty()) {
    std::cerr << "error: --mapped requires --orig-graph <path to the unmapped DFG>\n";
    print_usage();
    return 1;
  }
  if (!mapped &&
      (orig_graph_path.size() || fifo_depth != 2 || keep_wires || !fu_config_path.empty())) {
    std::cerr
        << "error: --orig-graph/--fifo-depth/--keep-wires/--fu-config only apply with --mapped\n";
    print_usage();
    return 1;
  }

  try {
    IoConfig io_config;
    if (have_io_config) {
      io_config = load_io_config(io_config_path, seed, have_seed);
    }

    if (have_random_inputs) {
      uint64_t actual_seed = have_seed ? seed : std::random_device{}();
      size_t n = mapped ? generate_random_input_files_mapped(graph_path, orig_graph_path,
                                                               random_input_count, actual_seed,
                                                               io_config)
                         : generate_random_input_files(graph_path, random_input_count, actual_seed);
      if (!quiet) {
        std::cerr << "generated " << random_input_count << " random dataflit(s) for " << n
                   << " input node(s) (seed=" << actual_seed << ")\n";
      }
    }

    PrimitiveSet prims = load_primitive_set(primitives_spec);
    Graph g = mapped ? Graph::load_from_mapped_dot(graph_path, orig_graph_path, fifo_depth,
                                                     keep_wires, fu_config_path, io_config, prims)
                      : Graph::load_from_dot(graph_path, io_config, prims);

    for (auto& [region_name, path] : mem_init_specs) {
      auto it = g.mem_regions.find(region_name);
      if (it == g.mem_regions.end()) {
        throw LoadError("--mem-init: no memory-mapped node in this graph references region '" +
                         region_name + "'");
      }
      load_mem_image(path, *it->second);
    }

    std::unique_ptr<CsvTraceSink> csv_trace;
    std::unique_ptr<VcdTraceSink> vcd_trace;
    std::unique_ptr<StatsCollector> stats_collector;
    std::vector<TraceObserver*> observers;
    if (have_trace) {
      csv_trace = std::make_unique<CsvTraceSink>(trace_path);
      observers.push_back(csv_trace.get());
    }
    if (have_vcd) {
      vcd_trace = std::make_unique<VcdTraceSink>(vcd_path, g);
      observers.push_back(vcd_trace.get());
    }
    if (have_stats || have_stats_out) {
      stats_collector = std::make_unique<StatsCollector>();
      observers.push_back(stats_collector.get());
    }

    Simulator sim;
    SimStats stats = sim.run(g, max_cycles, observers, verbose);

    // Report stats for both normal drain and deadlock/timeout outcomes --
    // a timeout's stall/starve breakdown is exactly what's useful for
    // diagnosing why it deadlocked, so this must run before the early
    // return below. --mem-dump is the same spirit: a partial memory
    // image is useful for debugging a deadlock too, not just a clean
    // drain.
    if (stats_collector) {
      prims.describe(std::cout);
      std::cout << "\n";
      stats_collector->print_summary(std::cout, g, stats.cycles);
      if (have_stats_out) {
        stats_collector->write_csv(stats_out_path, g);
      }
    }

    for (auto& [region_name, path] : mem_dump_specs) {
      auto it = g.mem_regions.find(region_name);
      if (it == g.mem_regions.end()) {
        throw LoadError("--mem-dump: no memory-mapped node in this graph references region '" +
                         region_name + "'");
      }
      dump_mem_image(path, *it->second);
    }

    if (stats.result == RunResult::MaxCyclesReached) return 2;

    if (!quiet) {
      for (SinkNode* s : g.sinks) {
        if (s->expect_count() >= 0 && static_cast<uint64_t>(s->expect_count()) != s->received_count()) {
          std::cerr << "warning: sink '" << s->name() << "' expected " << s->expect_count()
                     << " tokens but received " << s->received_count() << "\n";
        }
      }
    }

    for (SinkNode* s : g.sinks) {
      std::cout << s->name() << ": file=" << s->file_path() << " tokens=" << s->received_count()
                << " cycles=" << stats.cycles << "\n";
    }
    return 0;
  } catch (const LoadError& e) {
    std::cerr << "load error: " << e.what() << "\n";
    return 1;
  } catch (const FatalRuntimeError& e) {
    std::cerr << "fatal runtime error: " << e.what() << "\n";
    return 3;
  } catch (const std::exception& e) {
    std::cerr << "internal error: " << e.what() << "\n";
    return 3;
  }
}
