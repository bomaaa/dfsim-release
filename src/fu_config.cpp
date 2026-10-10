#include "fu_config.h"

#include <fstream>
#include <sstream>

#include "alu_ops.h"
#include "errors.h"

FuConfig load_fu_config(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw LoadError("--fu-config: cannot open '" + path + "' for reading");

  FuConfig cfg;
  std::string raw_line;
  int lineno = 0;
  while (std::getline(in, raw_line)) {
    lineno++;
    std::string line = raw_line.substr(0, raw_line.find('#'));
    std::istringstream iss(line);
    std::string mnemonic;
    if (!(iss >> mnemonic)) continue;  // blank (or fully-commented) line

    int latency = 0;
    if (!(iss >> latency)) {
      throw LoadError("--fu-config '" + path + "': line " + std::to_string(lineno) +
                       ": expected '<mnemonic> <latency>', got '" + raw_line + "'");
    }
    std::string trailing;
    if (iss >> trailing) {
      throw LoadError("--fu-config '" + path + "': line " + std::to_string(lineno) +
                       ": unexpected extra token '" + trailing + "'");
    }
    if (latency < 1) {
      throw LoadError("--fu-config '" + path + "': line " + std::to_string(lineno) +
                       ": latency must be >= 1, got " + std::to_string(latency));
    }
    if (!find_op(mnemonic)) {
      throw LoadError("--fu-config '" + path + "': line " + std::to_string(lineno) +
                       ": unrecognized op mnemonic '" + mnemonic + "'");
    }
    if (cfg.ops.count(mnemonic)) {
      throw LoadError("--fu-config '" + path + "': duplicate entry for mnemonic '" + mnemonic +
                       "' (line " + std::to_string(lineno) + ")");
    }
    cfg.ops[mnemonic] = FuConfig::Entry{latency};
  }
  if (cfg.ops.empty()) {
    throw LoadError("--fu-config '" + path + "': no op entries found");
  }
  return cfg;
}
