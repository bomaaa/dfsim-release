#include "io_config.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

#include "errors.h"

namespace {

std::unordered_map<std::string, std::string> parse_kv_tokens(std::istringstream& iss) {
  std::unordered_map<std::string, std::string> kv;
  std::string tok;
  while (iss >> tok) {
    size_t eq = tok.find('=');
    if (eq == std::string::npos) throw std::runtime_error("expected key=value token, got '" + tok + "'");
    std::string key = tok.substr(0, eq);
    std::string val = tok.substr(eq + 1);
    if (kv.count(key)) throw std::runtime_error("duplicate key '" + key + "' on this line");
    kv[key] = val;
  }
  return kv;
}

void check_known_keys(const std::unordered_map<std::string, std::string>& kv,
                       const std::unordered_set<std::string>& allowed, const char* directive) {
  for (auto& [k, v] : kv) {
    (void)v;
    if (!allowed.count(k)) {
      throw std::runtime_error("unrecognized key '" + k + "' on a " + std::string(directive) + " line");
    }
  }
}

uint32_t parse_u32(const std::string& s, const std::string& ctx) {
  try {
    size_t idx = 0;
    unsigned long v = std::stoul(s, &idx, 0);  // base 0: accepts a 0x prefix or plain decimal
    if (idx != s.size()) throw std::invalid_argument("trailing characters");
    if (v > 0xFFFFFFFFUL) throw std::out_of_range("exceeds 32 bits");
    return static_cast<uint32_t>(v);
  } catch (const std::exception&) {
    throw std::runtime_error(ctx + "='" + s + "' must be an unsigned 32-bit integer (decimal or 0x hex)");
  }
}

uint64_t parse_u64(const std::string& s, const std::string& ctx) {
  try {
    size_t idx = 0;
    unsigned long long v = std::stoull(s, &idx, 0);
    if (idx != s.size()) throw std::invalid_argument("trailing characters");
    return static_cast<uint64_t>(v);
  } catch (const std::exception&) {
    throw std::runtime_error(ctx + "='" + s + "' must be an unsigned 64-bit integer");
  }
}

double parse_prob(const std::string& s, const std::string& ctx) {
  try {
    size_t idx = 0;
    double v = std::stod(s, &idx);
    if (idx != s.size()) throw std::invalid_argument("trailing characters");
    if (v < 0.0 || v > 1.0) throw std::out_of_range("out of [0,1]");
    return v;
  } catch (const std::exception&) {
    throw std::runtime_error(ctx + "='" + s + "' must be a probability in [0,1]");
  }
}

// Unlike parse_prob, clock_ns= is a real physical duration with no [0,1]
// ceiling -- a distinct helper rather than reusing (and misleadingly
// clamping) parse_prob.
double parse_positive_double(const std::string& s, const std::string& ctx) {
  try {
    size_t idx = 0;
    double v = std::stod(s, &idx);
    if (idx != s.size()) throw std::invalid_argument("trailing characters");
    if (!(v > 0.0)) throw std::out_of_range("must be positive");
    return v;
  } catch (const std::exception&) {
    throw std::runtime_error(ctx + "='" + s + "' must be a positive number");
  }
}

DimCfg parse_dim(const std::unordered_map<std::string, std::string>& kv, const std::string& axis) {
  DimCfg d;
  auto get = [&](const char* prefix, uint32_t def) -> uint32_t {
    std::string key = prefix + axis;
    auto it = kv.find(key);
    return it == kv.end() ? def : parse_u32(it->second, "'" + key + "'");
  };
  d.dim = get("dim", 1);
  d.inc = get("inc", 1);
  d.ld = get("ld", 0);
  d.start = get("start", 0);
  if (d.dim < 1) throw std::runtime_error("'dim" + axis + "' must be >= 1");
  if (d.inc < 1) {
    throw std::runtime_error("'inc" + axis + "' must be >= 1 (inc=0 would never advance -- infinite loop)");
  }
  return d;
}

}  // namespace

IoConfig load_io_config(const std::string& path, uint64_t global_seed, bool have_global_seed) {
  std::ifstream in(path);
  if (!in) throw LoadError("--io-config: cannot open '" + path + "' for reading");

  static const std::unordered_set<std::string> kRateCommonKeys = {"rate"};
  static const std::unordered_set<std::string> kRateRandomKeys = {"rate", "p", "seed"};
  static const std::unordered_set<std::string> kRateDutyKeys = {"rate", "active", "period"};
  static const std::unordered_set<std::string> kMemKeys = {
      "mem",    "dimx", "incx", "ldx", "startx", "dimy",    "incy",           "ldy",
      "starty", "dimz", "incz", "ldz", "startz", "base",    "region",
      "max_outstanding", "latency",
  };
  static const std::unordered_set<std::string> kRegionFixedKeys = {"timing"};
  static const std::unordered_set<std::string> kRegionRamulatorKeys = {"timing", "config", "clock_ns"};

  IoConfig cfg;
  std::string raw_line;
  int lineno = 0;
  while (std::getline(in, raw_line)) {
    lineno++;
    std::string line = raw_line.substr(0, raw_line.find('#'));
    std::istringstream iss(line);
    std::string node_name;
    if (!(iss >> node_name)) continue;  // blank (or fully-commented) line

    try {
      if (node_name == "region") {
        std::string region_name;
        if (!(iss >> region_name)) throw std::runtime_error("'region' directive missing a region name");
        if (cfg.regions.count(region_name)) {
          throw std::runtime_error("duplicate 'region' directive for region '" + region_name + "'");
        }
        auto kv = parse_kv_tokens(iss);
        if (!kv.count("timing")) throw std::runtime_error("'region' directive requires 'timing='");
        RegionConfig rc;
        const std::string& timing = kv.at("timing");
        if (timing == "fixed") {
          check_known_keys(kv, kRegionFixedKeys, "region timing=fixed");
          rc.timing = RegionConfig::Timing::Fixed;
        } else if (timing == "ramulator") {
          check_known_keys(kv, kRegionRamulatorKeys, "region timing=ramulator");
          if (!kv.count("config")) throw std::runtime_error("region timing=ramulator requires 'config='");
          if (!kv.count("clock_ns")) throw std::runtime_error("region timing=ramulator requires 'clock_ns='");
          rc.timing = RegionConfig::Timing::Ramulator;
          rc.ramulator_config_path = kv.at("config");
          {
            std::ifstream cfg_check(rc.ramulator_config_path);
            if (!cfg_check) {
              throw std::runtime_error("region '" + region_name + "' config='" +
                                        rc.ramulator_config_path + "' cannot be opened for reading");
            }
          }
          rc.clock_ns = parse_positive_double(kv.at("clock_ns"), "'clock_ns'");
        } else {
          throw std::runtime_error("unrecognized timing= value '" + timing +
                                    "' (expected fixed/ramulator)");
        }
        cfg.regions[region_name] = rc;
        continue;
      }

      auto kv = parse_kv_tokens(iss);
      IoNodeConfig& node_cfg = cfg.nodes[node_name];

      bool has_rate = kv.count("rate") != 0;
      bool has_mem = kv.count("mem") != 0;
      if (has_rate && has_mem) {
        throw std::runtime_error("a single line cannot set both rate= and mem= -- use two lines");
      }
      if (has_rate) {
        if (node_cfg.rate) throw std::runtime_error("duplicate rate= directive for node '" + node_name + "'");
        RateConfig rc;
        const std::string& mode = kv.at("rate");
        if (mode == "elastic") {
          check_known_keys(kv, kRateCommonKeys, "rate=elastic");
          rc.mode = RateMode::Elastic;
        } else if (mode == "random") {
          check_known_keys(kv, kRateRandomKeys, "rate=random");
          rc.mode = RateMode::Random;
          if (!kv.count("p")) throw std::runtime_error("rate=random requires 'p='");
          rc.p = parse_prob(kv.at("p"), "'p'");
          if (kv.count("seed")) {
            rc.seed = parse_u64(kv.at("seed"), "'seed'");
          } else if (have_global_seed) {
            rc.seed = global_seed ^ (std::hash<std::string>{}(node_name) * 0x9E3779B97F4A7C15ULL);
          } else {
            throw std::runtime_error("rate=random with no 'seed=' requires a global --seed");
          }
        } else if (mode == "duty") {
          check_known_keys(kv, kRateDutyKeys, "rate=duty");
          rc.mode = RateMode::Duty;
          if (!kv.count("active") || !kv.count("period")) {
            throw std::runtime_error("rate=duty requires 'active=' and 'period='");
          }
          rc.active = parse_u32(kv.at("active"), "'active'");
          rc.period = parse_u32(kv.at("period"), "'period'");
          if (rc.period < 1) throw std::runtime_error("'period' must be >= 1");
          if (rc.active > rc.period) throw std::runtime_error("'active' must be <= 'period'");
        } else {
          throw std::runtime_error("unrecognized rate= value '" + mode + "' (expected elastic/random/duty)");
        }
        node_cfg.rate = rc;
      } else if (has_mem) {
        if (node_cfg.mem) throw std::runtime_error("duplicate mem= directive for node '" + node_name + "'");
        check_known_keys(kv, kMemKeys, "mem=");
        MemNodeConfig mc;
        const std::string& dir = kv.at("mem");
        if (dir == "load") {
          mc.dir = MemNodeConfig::Dir::Load;
        } else if (dir == "store") {
          mc.dir = MemNodeConfig::Dir::Store;
        } else {
          throw std::runtime_error("unrecognized mem= value '" + dir + "' (expected load/store)");
        }

        mc.x = parse_dim(kv, "x");
        mc.y = parse_dim(kv, "y");
        mc.z = parse_dim(kv, "z");
        mc.base = kv.count("base") ? parse_u32(kv.at("base"), "'base'") : 0;
        if (kv.count("region")) mc.region = kv.at("region");

        bool has_outstanding = kv.count("max_outstanding") != 0;
        bool has_latency = kv.count("latency") != 0;
        if (mc.dir == MemNodeConfig::Dir::Store && (has_outstanding || has_latency)) {
          throw std::runtime_error("max_outstanding=/latency= only apply to mem=load, not mem=store");
        }
        if (has_outstanding) {
          mc.max_outstanding = parse_u32(kv.at("max_outstanding"), "'max_outstanding'");
          if (mc.max_outstanding < 1) throw std::runtime_error("'max_outstanding' must be >= 1");
        }
        if (has_latency) {
          mc.latency = parse_u32(kv.at("latency"), "'latency'");
          if (mc.latency < 1) throw std::runtime_error("'latency' must be >= 1");
          mc.latency_explicit = true;
        }
        node_cfg.mem = mc;
      } else {
        throw std::runtime_error("line must set either rate= or mem=");
      }
    } catch (const std::exception& e) {
      throw LoadError("--io-config '" + path + "': line " + std::to_string(lineno) + ": " + e.what());
    }
  }
  return cfg;
}

void warn_unmatched_io_config(const IoConfig& cfg, const std::vector<std::string>& io_names) {
  std::unordered_set<std::string> known(io_names.begin(), io_names.end());
  std::vector<std::string> unmatched;
  for (const auto& kv : cfg.nodes) {
    if (!known.count(kv.first)) unmatched.push_back(kv.first);
  }
  std::sort(unmatched.begin(), unmatched.end());
  for (const auto& name : unmatched) {
    std::cerr << "warning: --io-config entry '" << name
              << "' matches no input/output/mem node and is ignored"
                 " (a mapped netlist's io nodes are keyed by their original DFG id)\n";
  }
}
