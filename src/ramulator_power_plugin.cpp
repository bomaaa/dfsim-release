// Compiled only under WITH_RAMULATOR=1 (see the Makefile), like
// ramulator_timing_model.cpp, which attaches this plugin to every
// controller it creates. See ramulator_power.h for what is counted.
//
// Bank states come from the device itself (it has applied the command by
// the time on_issue runs), so opens and closes are counted from state
// transitions of the command's target banks: auto-precharge (RDA/WRA) and
// PREab are counted per bank actually closed, whatever the standard calls
// its commands. Time is integrated per domain lazily, at every command that
// touches the domain and at a snapshot, so the plugin costs nothing on
// cycles without commands.
#include <algorithm>
#include <sstream>
#include <unordered_map>

#include "ramulator/base/base.h"
#include "ramulator/controller/controller_base.h"
#include "ramulator/controller/plugin/i_controller_plugin.h"
#include "ramulator/dram/dram_spec.h"
#include "ramulator_power.h"

namespace Ramulator {

class DfsimPower;

namespace {
std::map<int, std::vector<DfsimPower*>>& registry() {
  static std::map<int, std::vector<DfsimPower*>> r;
  return r;
}
}  // namespace

class DfsimPower : public IControllerPlugin, public Implementation {
  RAMULATOR_REGISTER_IMPLEMENTATION(IControllerPlugin, DfsimPower, "DfsimPower")

 public:
  ~DfsimPower() override {
    auto it = registry().find(m_tag);
    if (it == registry().end()) return;
    auto& v = it->second;
    v.erase(std::remove(v.begin(), v.end(), this), v.end());
    if (v.empty()) registry().erase(it);
  }

  void init() override { RAMULATOR_PARSE_PARAM(m_tag, int, "tag").required(); }

  void setup(IFrontEnd*, IMemorySystem*) override {
    m_ctrl = cast_parent<ControllerBase>();
    const DRAMSpec& spec = *m_ctrl->m_device.m_spec;
    int domain_level = spec.get_level_id("Channel");
    for (const char* name : {"Rank", "PseudoChannel"})
      if (spec.has_level(name)) domain_level = spec.get_level_id(name);

    std::unordered_map<const DRAMNode*, int> domain_of_node;
    const auto& banks = m_ctrl->m_device.m_bank_nodes;
    m_bank_domain.resize(banks.size());
    m_bank_open.assign(banks.size(), false);
    for (size_t b = 0; b < banks.size(); ++b) {
      const DRAMNode* n = banks[b];
      while (n && n->m_level != domain_level) n = n->m_parent_node;
      auto [it, added] = domain_of_node.emplace(n, static_cast<int>(domain_of_node.size()));
      m_bank_domain[b] = it->second;
    }
    m_domains.assign(domain_of_node.size(), Domain{});
    for (const char* s : {"Opened", "Activating"})
      if (spec.has_state(s)) m_open_states.push_back(spec.get_state_id(s));

    auto timing = [&](std::initializer_list<const char*> names) {
      for (const char* n : names)
        if (spec.has_timing(n)) return spec.get_timing_value(n);
      return 0;
    };
    m_refresh_all = timing({"nRFC", "nRFCab"});
    m_refresh_bank = timing({"nRFCpb", "nRFCsb"});

    m_counts.standard = spec.standard_name;
    m_counts.domains = static_cast<int>(m_domains.size());
    m_counts.dq = spec.organization.dq;
    m_counts.channel_width = spec.channel_width;
    m_counts.tx_bytes = spec.get_tx_bytes();
    for (const char* n : {"nBL", "nBL_max", "nRAS", "nRP", "nRPab", "nRFC", "nRFCab", "nRFCpb", "nRFCsb", "tCK_ps"})
      if (spec.has_timing(n)) m_counts.timing[n] = spec.get_timing_value(n);
    registry()[m_tag].push_back(this);
  }

  void on_issue(const Request& req) override {
    const DRAMSpec& spec = *m_ctrl->m_device.m_spec;
    const int cmd = req.command;
    const auto& meta = spec.command_meta[cmd];
    const std::string& name = spec.command_names[cmd];
    const Clk_t clk = m_ctrl->m_clk;
    if (meta.is_accessing) {
      if (name.find("RD") != std::string::npos) m_counts.reads++;
      else if (name.find("WR") != std::string::npos) m_counts.writes++;
    }
    const int refresh = meta.is_refreshing
                            ? (spec.bank_targets[cmd] == BankTarget::All ? m_refresh_all : m_refresh_bank)
                            : -1;
    if (refresh >= 0) m_counts.refreshes[name]++;
    const auto& banks = m_ctrl->m_device.m_bank_nodes;
    m_ctrl->m_device.for_each_target_bank(cmd, req.addr_vec, [&](int b) {
      Domain& d = m_domains[m_bank_domain[b]];
      advance(d, clk);
      const bool open = is_open(banks[b]->m_state);
      if (open && !m_bank_open[b]) { m_counts.activations++; d.open++; }
      if (!open && m_bank_open[b]) { m_counts.precharges++; d.open--; }
      m_bank_open[b] = open;
      if (refresh >= 0) d.refresh_until = std::max<Clk_t>(d.refresh_until, clk + refresh);
    });
  }

  DramPowerCounts snapshot() const {
    DramPowerCounts c = m_counts;
    const Clk_t clk = m_ctrl->m_clk;
    c.cycles = static_cast<uint64_t>(clk);
    for (Domain d : m_domains) {
      advance(d, clk);
      c.active_cycles += d.active;
      c.idle_cycles += d.idle;
    }
    return c;
  }

 private:
  struct Domain {
    int open = 0;
    Clk_t last = 0, refresh_until = 0;
    uint64_t active = 0, idle = 0;
  };

  bool is_open(int state) const {
    return std::find(m_open_states.begin(), m_open_states.end(), state) != m_open_states.end();
  }

  // Accounts [d.last, clk): active while a bank is open or a refresh runs.
  static void advance(Domain& d, Clk_t clk) {
    if (clk <= d.last) return;
    const uint64_t dt = static_cast<uint64_t>(clk - d.last);
    uint64_t busy = dt;
    if (d.open == 0)
      busy = d.refresh_until > d.last ? std::min<uint64_t>(dt, static_cast<uint64_t>(d.refresh_until - d.last)) : 0;
    d.active += busy;
    d.idle += dt - busy;
    d.last = clk;
  }

  ControllerBase* m_ctrl = nullptr;
  int m_tag = 0;
  int m_refresh_all = 0, m_refresh_bank = 0;
  std::vector<int> m_open_states;
  std::vector<int> m_bank_domain;
  std::vector<bool> m_bank_open;
  std::vector<Domain> m_domains;
  DramPowerCounts m_counts;
};

}  // namespace Ramulator

std::vector<DramPowerCounts> dram_power_snapshot(int tag) {
  std::vector<DramPowerCounts> out;
  auto it = Ramulator::registry().find(tag);
  if (it == Ramulator::registry().end()) return out;
  for (const auto* p : it->second) out.push_back(p->snapshot());
  return out;
}

std::string format_dram_power(const std::vector<DramPowerCounts>& counts) {
  if (counts.empty()) return "";
  DramPowerCounts sum;
  std::map<std::string, uint64_t> refreshes;
  for (const auto& c : counts) {
    sum.domains += c.domains;
    sum.cycles = std::max(sum.cycles, c.cycles);
    sum.active_cycles += c.active_cycles;
    sum.idle_cycles += c.idle_cycles;
    sum.activations += c.activations;
    sum.precharges += c.precharges;
    sum.reads += c.reads;
    sum.writes += c.writes;
    for (const auto& [n, v] : c.refreshes) refreshes[n] += v;
  }
  const DramPowerCounts& first = counts.front();
  std::ostringstream o;
  o << "dram power (" << first.standard << "): channels=" << counts.size() << " domains=" << sum.domains
    << " dq=" << first.dq << " width=" << first.channel_width << " tx=" << first.tx_bytes << " cycles=" << sum.cycles
    << " active=" << sum.active_cycles << " idle=" << sum.idle_cycles << " act=" << sum.activations
    << " pre=" << sum.precharges << " rd=" << sum.reads << " wr=" << sum.writes;
  for (const auto& [n, v] : refreshes) o << " ref." << n << "=" << v;
  for (const auto& [n, v] : first.timing) o << " t." << n << "=" << v;
  return o.str();
}
