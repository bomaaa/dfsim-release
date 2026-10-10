#include "hex_file.h"

#include <algorithm>
#include <cctype>
#include <fstream>

#include "errors.h"

std::vector<uint32_t> load_hex_file(const std::string& path, const std::string& node_name) {
  std::ifstream in(path);
  if (!in) throw LoadError("input '" + node_name + "': cannot open input file '" + path + "'");
  std::vector<uint32_t> values;
  std::string line;
  int lineno = 0;
  while (std::getline(in, line)) {
    lineno++;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    size_t a = line.find_first_not_of(" \t");
    std::string trimmed =
        (a == std::string::npos) ? "" : line.substr(a, line.find_last_not_of(" \t") - a + 1);
    if (trimmed.empty() || trimmed[0] == '#') continue;
    bool ok = trimmed.size() == 8 && std::all_of(trimmed.begin(), trimmed.end(), [](char c) {
                return std::isxdigit(static_cast<unsigned char>(c));
              });
    if (!ok) {
      throw LoadError("input '" + node_name + "': malformed line " + std::to_string(lineno) +
                       " in '" + path + "': expected exactly 8 hex digits, got '" + trimmed + "'");
    }
    values.push_back(static_cast<uint32_t>(std::stoul(trimmed, nullptr, 16)));
  }
  return values;
}
