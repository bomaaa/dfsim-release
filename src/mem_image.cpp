#include "mem_image.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>
#include <vector>

#include "errors.h"

namespace {

bool is_8_hex_digits(const std::string& s) {
  return s.size() == 8 &&
         std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); });
}

}  // namespace

void load_mem_image(const std::string& path, MemoryRegion& region) {
  std::ifstream in(path);
  if (!in) throw LoadError("mem-image '" + path + "': cannot open for reading");

  std::unordered_set<uint32_t> seen;
  std::string raw_line;
  int lineno = 0;
  while (std::getline(in, raw_line)) {
    lineno++;
    std::string line = raw_line.substr(0, raw_line.find('#'));
    size_t a = line.find_first_not_of(" \t\r");
    std::string trimmed =
        (a == std::string::npos) ? "" : line.substr(a, line.find_last_not_of(" \t\r") - a + 1);
    if (trimmed.empty()) continue;

    size_t colon = trimmed.find(':');
    if (colon == std::string::npos) {
      throw LoadError("mem-image '" + path + "': line " + std::to_string(lineno) +
                       ": expected '<addr_hex>:<data_hex>', got '" + trimmed + "'");
    }
    std::string addr_str = trimmed.substr(0, colon);
    std::string data_str = trimmed.substr(colon + 1);
    if (!is_8_hex_digits(addr_str) || !is_8_hex_digits(data_str)) {
      throw LoadError("mem-image '" + path + "': line " + std::to_string(lineno) +
                       ": both addr and data must be exactly 8 hex digits, got '" + trimmed + "'");
    }
    uint32_t addr = static_cast<uint32_t>(std::stoul(addr_str, nullptr, 16));
    uint32_t data = static_cast<uint32_t>(std::stoul(data_str, nullptr, 16));
    if (addr % 4 != 0) {
      throw LoadError("mem-image '" + path + "': line " + std::to_string(lineno) + ": addr " +
                       addr_str + " is not word-aligned (must be a multiple of 4)");
    }
    if (!seen.insert(addr).second) {
      throw LoadError("mem-image '" + path + "': line " + std::to_string(lineno) +
                       ": duplicate address " + addr_str);
    }
    region.write32(addr, data);
  }
}

void dump_mem_image(const std::string& path, const MemoryRegion& region) {
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out) throw LoadError("mem-image '" + path + "': cannot open for writing");

  std::vector<uint32_t> addrs;
  addrs.reserve(region.word_count());
  for (auto& [addr, data] : region.words_view()) addrs.push_back(addr);
  std::sort(addrs.begin(), addrs.end());

  for (uint32_t addr : addrs) {
    std::ostringstream oss;
    oss << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << addr << ":"
        << std::setw(8) << std::setfill('0') << region.read32(addr);
    out << oss.str() << "\n";
  }
}
