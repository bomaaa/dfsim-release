#include "trace_vcd.h"

#include <bitset>

#include "errors.h"

namespace {
// VCD identifier codes: any printable ASCII 33('!')..126('~'), 94 symbols,
// multi-character on rollover -- a base-94 counter is plenty for the
// handful of signals a graph like this produces.
std::string make_id(int n) {
  constexpr int kBase = 94;
  std::string s;
  do {
    s += static_cast<char>('!' + (n % kBase));
    n /= kBase;
  } while (n > 0);
  return s;
}

std::string bits32(uint32_t v) { return std::bitset<32>(v).to_string(); }
std::string bits64(uint64_t v) { return std::bitset<64>(v).to_string(); }
}  // namespace

std::string VcdTraceSink::alloc_id() { return make_id(next_id_counter_++); }

void VcdTraceSink::declare_signal(const Channel* ch, const std::string& name) {
  Signal sig;
  sig.ch = ch;
  sig.ids.valid_id = alloc_id();
  sig.ids.ready_id = alloc_id();
  sig.ids.data_id = alloc_id();
  out_ << "$var wire 1 " << sig.ids.valid_id << " valid_" << name << " $end\n";
  out_ << "$var wire 1 " << sig.ids.ready_id << " ready_" << name << " $end\n";
  out_ << "$var wire 32 " << sig.ids.data_id << " data_" << name << " [31:0] $end\n";
  signals_.push_back(std::move(sig));
}

VcdTraceSink::VcdTraceSink(const std::string& path, Graph& g) {
  out_.open(path, std::ios::out | std::ios::trunc);
  if (!out_) throw LoadError("cannot open VCD file '" + path + "' for writing");

  out_ << "$date today $end\n";
  out_ << "$version dfsim VCD export $end\n";
  out_ << "$timescale 1ns $end\n";
  out_ << "$scope module dfsim $end\n";

  clk_id_ = alloc_id();
  out_ << "$var wire 1 " << clk_id_ << " clk $end\n";
  cycle_id_ = alloc_id();
  out_ << "$var wire 64 " << cycle_id_ << " cycle [63:0] $end\n";

  for (auto& np : g.nodes) {
    Node* n = np.get();
    auto& outs = n->outputs_mut();
    auto ins = n->input_ports();
    if (outs.empty() && ins.empty()) continue;  // nothing to trace on this node
    out_ << "$scope module " << n->name() << " $end\n";
    for (size_t i = 0; i < outs.size(); ++i) {
      std::string name = outs.size() > 1 ? std::to_string(i) : "";
      // Bare "valid"/"ready"/"data" for a singleton output, matching this
      // project's pre-existing naming exactly (declare_signal always
      // prefixes with "valid_"/etc., so an empty name here would leave a
      // trailing underscore -- special-cased instead of complicating
      // declare_signal itself for this one legacy-naming case).
      if (name.empty()) {
        Signal sig;
        sig.ch = &outs[i];
        sig.ids.valid_id = alloc_id();
        sig.ids.ready_id = alloc_id();
        sig.ids.data_id = alloc_id();
        out_ << "$var wire 1 " << sig.ids.valid_id << " valid $end\n";
        out_ << "$var wire 1 " << sig.ids.ready_id << " ready $end\n";
        out_ << "$var wire 32 " << sig.ids.data_id << " data [31:0] $end\n";
        signals_.push_back(std::move(sig));
      } else {
        declare_signal(&outs[i], name);
      }
    }
    for (auto& [label, ch] : ins) {
      declare_signal(ch, label);
    }
    out_ << "$upscope $end\n";
  }
  out_ << "$upscope $end\n";
  out_ << "$enddefinitions $end\n";
}

void VcdTraceSink::dump_signal(Signal& sig, bool force_all) {
  LastValue cur{sig.ch->data, sig.ch->valid, sig.ch->ready};

  if (force_all || !sig.has_last || sig.last.valid != cur.valid) {
    out_ << (cur.valid ? '1' : '0') << sig.ids.valid_id << "\n";
  }
  if (force_all || !sig.has_last || sig.last.ready != cur.ready) {
    out_ << (cur.ready ? '1' : '0') << sig.ids.ready_id << "\n";
  }
  if (force_all || !sig.has_last || sig.last.data != cur.data) {
    out_ << "b" << bits32(cur.data) << " " << sig.ids.data_id << "\n";
  }
  sig.last = cur;
  sig.has_last = true;
}

void VcdTraceSink::log_cycle(uint64_t cycle, Graph& g) {
  (void)g;  // signals_ was built once at construction; only channel state is re-read here
  bool first = !wrote_initial_;
  wrote_initial_ = true;

  uint64_t t_rise = 2 * cycle;
  uint64_t t_fall = 2 * cycle + 1;

  out_ << "#" << t_rise << "\n";
  if (first) out_ << "$dumpvars\n";
  out_ << "1" << clk_id_ << "\n";
  out_ << "b" << bits64(cycle) << " " << cycle_id_ << "\n";
  for (auto& sig : signals_) {
    dump_signal(sig, /*force_all=*/first);
  }
  if (first) out_ << "$end\n";

  out_ << "#" << t_fall << "\n";
  out_ << "0" << clk_id_ << "\n";
}
