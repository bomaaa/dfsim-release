#include "random_input.h"

#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>

#include "errors.h"
#include "graph.h"

namespace {

// A uniformly-random 32-bit pattern, resampled until its IEEE-754 exponent
// field (bits 30..23) lands in [1,254] -- i.e. a finite, non-zero, normal
// float32. Exponent 0 covers subnormals and +/-0; exponent 255 covers
// +/-inf and NaN. ~99.2% of random 32-bit patterns already satisfy this
// (254/256 exponent values), so the reject loop essentially never repeats.
uint32_t random_normal_float_bits(std::mt19937_64& rng) {
  std::uniform_int_distribution<uint32_t> dist(0, 0xFFFFFFFFu);
  for (;;) {
    uint32_t bits = dist(rng);
    uint32_t exponent = (bits >> 23) & 0xFFu;
    if (exponent != 0 && exponent != 0xFFu) return bits;
  }
}

void write_random_hex_file(const std::string& path, uint64_t count, std::mt19937_64& rng) {
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out) throw LoadError("--random-inputs: cannot open '" + path + "' for writing");
  for (uint64_t i = 0; i < count; ++i) {
    uint32_t bits = random_normal_float_bits(rng);
    std::ostringstream oss;
    oss << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << bits;
    out << oss.str() << "\n";
  }
}

size_t generate_for_list(const std::vector<std::pair<std::string, std::string>>& inputs,
                          uint64_t count, uint64_t seed) {
  std::mt19937_64 rng(seed);
  for (auto& [name, file] : inputs) {
    (void)name;
    write_random_hex_file(file, count, rng);
  }
  return inputs.size();
}

}  // namespace

size_t generate_random_input_files(const std::string& graph_path, uint64_t count, uint64_t seed) {
  return generate_for_list(Graph::list_input_file_paths(graph_path), count, seed);
}

size_t generate_random_input_files_mapped(const std::string& mapped_path,
                                           const std::string& orig_dfg_path, uint64_t count,
                                           uint64_t seed, const IoConfig& io_config) {
  return generate_for_list(
      Graph::list_input_file_paths_mapped(mapped_path, orig_dfg_path, io_config), count, seed);
}
