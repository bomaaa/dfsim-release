#include "alu_ops.h"

#include <array>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <sstream>

#include "errors.h"

namespace {

// Latencies for every f-prefixed op (and Fma/Fmsub/Cmp) are taken directly
// from the real fpunit_Riken_32b_U21 hardware, not guessed:
// cgrame_FPUnit_Riken_wrapper_size_32 tracks result-readiness with a 23-bit
// shift register and reads bit B for the configured opcode, B chosen so
// register[B] holds the shifted-in valid bit exactly `24-B` cycles after
// entry -- decoded per opcode as 4/4/4/4/4/5/9/7/13/1 cycles for
// add/sub/mul/fma/fmsub/exp/log/div/sqrt/cmp respectively (fpunit_Riken's
// opcodes 0-9). Notably fadd/fsub/fmul share *the same* 4-cycle latency as
// fma: the unit's adder input is always fed from the multiplier's output
// (fpadd.X = fpmult.R), even for a plain add (which multiplies by a wired
// constant 1.0) -- there is no separate, cheaper standalone adder in this
// hardware. int add/sub/mul/div/and/or/xor/not and fsin/fcos/ftan have no
// counterpart in fpunit_Riken at all (no opcode slot for them in its
// 4-bit/10-value opcode field) -- their latencies below remain placeholders
// for whatever unmodeled unit would actually execute them.
constexpr std::array<OpInfo, 23> kOpTable = {{
    {Op::Add, "add", 2, 1},
    {Op::Sub, "sub", 2, 1},
    {Op::Mul, "mul", 2, 2},
    {Op::Div, "div", 2, 8},
    {Op::And, "and", 2, 1},
    {Op::Or, "or", 2, 1},
    {Op::Xor, "xor", 2, 1},
    {Op::Not, "not", 1, 1},
    {Op::FAdd, "fadd", 2, 4},
    {Op::FSub, "fsub", 2, 4},
    {Op::FMul, "fmul", 2, 4},
    {Op::FDiv, "fdiv", 2, 7},
    {Op::FExp, "fexp", 1, 5},
    {Op::FSqrt, "fsqrt", 1, 13},
    // "sqrt" is this project's n-body DFG source toolchain's spelling for
    // the same op (its node *label* says "fsqrt_...", but the opcode
    // attribute itself is bare "sqrt") -- an alias onto the same Op::FSqrt,
    // not a separate operation.
    {Op::FSqrt, "sqrt", 1, 13},
    {Op::FLog, "flog", 1, 9},
    {Op::FSin, "fsin", 1, 12},
    {Op::FCos, "fcos", 1, 12},
    {Op::FTan, "ftan", 1, 12},
    // Ternary: a*b+c, single rounding -- fpunit_Riken opcode 3.
    {Op::Fma, "ffma", 3, 4},
    // Ternary: a*b-c, single rounding -- fpunit_Riken opcode 4 (in_c routed
    // through the same sign-inversion mux subtraction uses).
    {Op::Fmsub, "fmsub", 3, 4},
    // "ffms" is this project's blackscholes DFG source toolchain's spelling
    // for the same op -- an alias onto the same Op::Fmsub, not a separate
    // operation (same pattern as "sqrt"/"fsqrt" above).
    {Op::Fmsub, "ffms", 3, 4},
    // a<b (unsigned), 0/1 result -- fpunit_Riken opcode 9 (cgrame_op_cmp).
    // Bypasses the FP datapath entirely, hence the much shorter latency.
    {Op::Cmp, "cmp", 2, 1},
}};

std::string hex8(uint32_t v) {
  std::ostringstream oss;
  oss << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << v;
  return oss.str();
}

}  // namespace

const OpInfo* find_op(const std::string& mnemonic) {
  for (const auto& info : kOpTable) {
    if (mnemonic == info.mnemonic) return &info;
  }
  return nullptr;
}

const OpInfo* find_op_info(Op op) {
  for (const auto& info : kOpTable) {
    if (info.op == op) return &info;
  }
  return nullptr;
}

float bits_to_float(uint32_t bits) {
  float f;
  std::memcpy(&f, &bits, sizeof(f));
  return f;
}

uint32_t float_to_bits(float f) {
  uint32_t bits;
  std::memcpy(&bits, &f, sizeof(bits));
  return bits;
}

uint32_t compute_op(Op op, uint32_t a_bits, uint32_t b_bits, uint32_t c_bits,
                     const std::string& node_name, uint64_t cycle) {
  switch (op) {
    case Op::Add:
      return a_bits + b_bits;
    case Op::Sub:
      return a_bits - b_bits;
    case Op::Mul:
      return static_cast<uint32_t>(static_cast<uint64_t>(a_bits) *
                                    static_cast<uint64_t>(b_bits));
    case Op::Div: {
      int32_t a = static_cast<int32_t>(a_bits);
      int32_t b = static_cast<int32_t>(b_bits);
      if (b == 0) {
        throw FatalRuntimeError(
            "integer divide by zero at node '" + node_name + "', cycle " +
            std::to_string(cycle) + ": a=0x" + hex8(a_bits) + " b=0x" + hex8(b_bits));
      }
      int64_t r = static_cast<int64_t>(a) / static_cast<int64_t>(b);
      return static_cast<uint32_t>(static_cast<int32_t>(r));
    }
    case Op::And:
      return a_bits & b_bits;
    case Op::Or:
      return a_bits | b_bits;
    case Op::Xor:
      return a_bits ^ b_bits;
    case Op::Not:
      return ~a_bits;
    case Op::FAdd:
      return float_to_bits(bits_to_float(a_bits) + bits_to_float(b_bits));
    case Op::FSub:
      return float_to_bits(bits_to_float(a_bits) - bits_to_float(b_bits));
    case Op::FMul:
      return float_to_bits(bits_to_float(a_bits) * bits_to_float(b_bits));
    case Op::FDiv:
      return float_to_bits(bits_to_float(a_bits) / bits_to_float(b_bits));
    case Op::FExp:
      return float_to_bits(std::exp(bits_to_float(a_bits)));
    case Op::FSqrt:
      return float_to_bits(std::sqrt(bits_to_float(a_bits)));
    case Op::FLog:
      return float_to_bits(std::log(bits_to_float(a_bits)));
    case Op::FSin:
      return float_to_bits(std::sin(bits_to_float(a_bits)));
    case Op::FCos:
      return float_to_bits(std::cos(bits_to_float(a_bits)));
    case Op::FTan:
      return float_to_bits(std::tan(bits_to_float(a_bits)));
    case Op::Fma:
      // std::fma: correctly-rounded a*b+c in one step. Deliberately not
      // bits_to_float(a)*bits_to_float(b) + bits_to_float(c), which rounds
      // twice (once after the multiply, once after the add) and can differ
      // from true hardware FMA in the last bit -- the whole point of a
      // dedicated fma op is to avoid that.
      return float_to_bits(
          std::fma(bits_to_float(a_bits), bits_to_float(b_bits), bits_to_float(c_bits)));
    case Op::Fmsub:
      // Same single-rounding rationale as Fma, just a*b-c.
      return float_to_bits(
          std::fma(bits_to_float(a_bits), bits_to_float(b_bits), -bits_to_float(c_bits)));
    case Op::Cmp:
      // Matches cgrame_op_cmp exactly: unsigned compare on the raw 32-bit
      // vector (not signed int, not float), result is plain 0 or 1.
      return (a_bits < b_bits) ? 1u : 0u;
  }
  throw FatalRuntimeError("internal error: unknown op dispatched at node '" + node_name + "'");
}
