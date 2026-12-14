#pragma once
// Shared stimulus for the primitive calibrations (calibration/<fabric>/):
// each fabric's RTL side (rtl_side.cpp, one Verilated module per build) and
// dfsim side (dfsim_side.cpp, dfsim's primitives under that fabric's
// preset) run exactly these scenarios and print the same trace format, so
// the two outputs must be identical line for line.
//
// Per cycle c: the producer presents its next token if available
// (avail <= c), output o is ready iff ready(o, c), and a transfer happens
// on valid && ready. Traces list the cycles of every transfer.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace calib {

struct Token {
  int avail;
  uint32_t data;
};

struct Scenario {
  std::string name;
  std::vector<Token> tokens;
  // ready pattern per output (index 0 and 1), as a function of the cycle.
  bool (*ready)(int output, int cycle, uint32_t seed);
  int cycles;
  uint32_t seed = 0;
};

inline uint32_t hash32(uint32_t x) {
  x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
  return x;
}

inline float f(int i) { return static_cast<float>(i); }
inline uint32_t bits(float v) { uint32_t u; __builtin_memcpy(&u, &v, 4); return u; }

// Token data: small integers as float32 bit patterns, so a multiply-add of
// them is exact (identical whether fused or separately rounded).
inline std::vector<Token> stream(int n, int from = 0) {
  std::vector<Token> v;
  for (int i = 0; i < n; ++i) v.push_back({from, bits(f(i + 1))});
  return v;
}

inline std::vector<Token> random_tokens(int n, uint32_t seed) {
  std::vector<Token> v;
  int t = 0;
  for (int i = 0; i < n; ++i) {
    uint32_t h = hash32(seed * 7919u + static_cast<uint32_t>(i));
    if (h % 3 == 0) t += 1 + static_cast<int>(h % 4);  // occasional gaps
    v.push_back({t, bits(f(i + 1))});
  }
  return v;
}

inline bool always(int, int, uint32_t) { return true; }
inline bool stop_2_4(int, int c, uint32_t) { return c < 2 || c > 4; }
inline bool stop_3_5(int, int c, uint32_t) { return c < 3 || c > 5; }
inline bool stop_until_3(int, int c, uint32_t) { return c > 2; }
inline bool odd_branch_even_cycles(int o, int c, uint32_t) { return o == 0 || c % 2 == 0; }
inline bool random_ready(int o, int c, uint32_t seed) {
  return hash32(seed * 104729u + static_cast<uint32_t>(c) * 2u + static_cast<uint32_t>(o)) % 3 != 0;
}

inline std::vector<Scenario> scenarios() {
  return {
      {"stream", stream(6), always, 20},
      {"late_tokens_stop_2_4", {{3, bits(1.0f)}, {3, bits(2.0f)}}, stop_2_4, 14},
      {"bubble_stop_3_5", {{0, bits(1.0f)}, {2, bits(2.0f)}}, stop_3_5, 16},
      {"empty_stopped_until_3", stream(1), stop_until_3, 12},
      {"stream_slow_branch1", stream(5), odd_branch_even_cycles, 20},
      {"random_a", random_tokens(60, 1), random_ready, 260, 1},
      {"random_b", random_tokens(60, 2), random_ready, 260, 2},
      {"random_c", random_tokens(60, 3), random_ready, 260, 3},
  };
}

struct Trace {
  std::vector<int> in;
  std::vector<int> out[2];
  std::vector<uint32_t> data[2];
};

// with_data=false for a module that carries no data (a valid/stop-only
// FU wrapper): only transfer cycles are printed.
inline void print(const std::string& prim, const Scenario& s, const Trace& t, int outputs,
                  bool with_data = true) {
  auto list = [](const std::vector<int>& v) {
    std::string r;
    for (int x : v) r += (r.empty() ? "" : ",") + std::to_string(x);
    return r;
  };
  std::printf("%s %s in=[%s]", prim.c_str(), s.name.c_str(), list(t.in).c_str());
  for (int o = 0; o < outputs; ++o) {
    std::string d;
    for (uint32_t x : t.data[o]) {
      char buf[16];
      std::snprintf(buf, sizeof buf, "%08X", x);
      d += (d.empty() ? "" : ",") + std::string(buf);
    }
    std::printf(" out%d=[%s]", o, list(t.out[o]).c_str());
    if (with_data) std::printf(" data%d=[%s]", o, d.c_str());
  }
  std::printf("\n");
}

}  // namespace calib
