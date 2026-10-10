#pragma once
#include <cstdint>
#include <string>

#include "io_config.h"

// --random-inputs N: auto-generates every opcode=input node's hex file
// (per Graph::list_input_file_paths' file=/<name>.hex resolution) with N
// random dataflits, so a graph can be simulated immediately without
// hand-authored test vectors. Meant to run BEFORE Graph::load_from_dot,
// which would otherwise fail trying to open files that don't exist yet.
//
// Each dataflit is a uniformly-random *normal* float32 bit pattern:
// finite, non-zero, and explicitly not subnormal (IEEE-754 exponent field
// in [1,254], excluding both the subnormal/zero range at 0 and the
// inf/NaN range at 255). Every 32-bit pattern is trivially also a valid
// int32 (two's-complement has no invalid bit patterns), so no exclusion
// is needed on that side.
//
// Returns the number of input files written. Throws LoadError if the graph
// fails to parse, or if any resolved file path can't be opened for writing.
size_t generate_random_input_files(const std::string& graph_path, uint64_t count, uint64_t seed);

// Mapped-format counterpart, per Graph::list_input_file_paths_mapped's
// resolution (<original_node_id>.hex, cross-referenced via maps_to_op).
// `io_config`, if non-empty, is forwarded to list_input_file_paths_mapped
// so a node --io-config overrides to mem=load/mem=store is correctly
// skipped (it needs --mem-init, not a generated .hex file).
size_t generate_random_input_files_mapped(const std::string& mapped_path,
                                           const std::string& orig_dfg_path, uint64_t count,
                                           uint64_t seed, const IoConfig& io_config = {});
