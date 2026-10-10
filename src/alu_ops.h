#pragma once
#include <cstdint>
#include <string>

// §4.3. add/sub/mul/div/and/or/xor/not treat the 32-bit payload as
// two's-complement int32; every f-prefixed op treats it as IEEE-754 binary32
// via bit-reinterpretation.
//
// Fma is an extension beyond the base spec's op table: a genuine 3-operand
// fused multiply-add, a*b+c computed with a single rounding step (not
// mul-then-add, which double-rounds) -- see compute_op. Its DOT mnemonic is
// "ffma" (matching this project's DFG source toolchain's convention), even
// though the more common name for this op in real ISAs is just "fma".
//
// Fmsub (a*b-c, single-rounded, mnemonic "fmsub") and Cmp (unsigned a<b,
// mnemonic "cmp") are further extensions, added after auditing the real
// fpunit_Riken_32b_U21 hardware: that unit's 10-opcode table
// includes both (opcode 4 and opcode 9 respectively) with no prior
// representation in this table at all.
enum class Op {
  Add, Sub, Mul, Div, And, Or, Xor, Not,
  FAdd, FSub, FMul, FDiv, FExp, FSqrt, FLog, FSin, FCos, FTan,
  Fma, Fmsub, Cmp
};

struct OpInfo {
  Op op;
  const char* mnemonic;
  int arity;             // 1 (unary), 2 (binary), or 3 (ternary, fma only)
  int default_latency;   // cycles, >= 1
};

// Returns nullptr if the mnemonic is not recognized.
const OpInfo* find_op(const std::string& mnemonic);

// Reverse lookup, for printing a mnemonic given only the enum (e.g.
// --stats' per-op grouping): the *first* table entry matching `op`. A few
// enum values have more than one mnemonic (e.g. FSqrt: "fsqrt"/"sqrt");
// this returns whichever is listed first in the table, not necessarily
// the spelling a given node was originally declared with.
const OpInfo* find_op_info(Op op);

// Computes the op's result as a raw 32-bit payload. `b_bits`/`c_bits` are
// ignored for ops of lower arity. Throws FatalRuntimeError for integer
// divide-by-zero (§4.3); float domain errors (fdiv by 0, fsqrt of negative,
// ...) are NOT special cased and simply propagate inf/NaN bit patterns.
// Cmp's result (0 or 1) is written as a plain int32 bit pattern, matching
// cgrame_op_cmp's own `a < b ? 1 : 0` (an unsigned compare on the raw
// 32-bit vector in the RTL, not a float or signed-int comparison).
uint32_t compute_op(Op op, uint32_t a_bits, uint32_t b_bits, uint32_t c_bits,
                     const std::string& node_name, uint64_t cycle);

float bits_to_float(uint32_t bits);
uint32_t float_to_bits(float f);
