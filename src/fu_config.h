#pragma once
#include <string>
#include <unordered_map>

// --fu-config (--mapped only): per-op-mnemonic latency overrides AND the
// allowed opcode set for one specific real function-unit variant, loaded
// from a small text file. Needed because different CGRA-ME PE generations
// wire fpunit_Riken up differently: the full 8x32 fabric's corrected
// wrapper supports the full 10-opcode set (add/sub/mul/fma/fmsub/exp/log/
// div/sqrt/cmp) with combinational (not registered) admission/valid
// timing, while the basic 8x32 fabric's unit -- same wrapper module name,
// same registered-admission logic the full fabric's fix replaced -- only
// wires up 5 of those (add/sub/mul/fma/fmsub; its opcode field is 3 bits,
// not 4). The built-in default table in alu_ops.cpp matches the corrected
// 10-opcode unit; use this to model a different or future PE variant
// without recompiling.
//
// File format: one entry per non-blank, non-comment line,
// "<mnemonic> <latency>" (whitespace-separated; a '#' starts a comment
// that runs to end of line, matching hex_file.h's convention). `mnemonic`
// must already be a recognized op (find_op, alu_ops.h) -- this file only
// says which subset of the built-in ops a given FU variant supports and
// what their real latency is; it can't invent new arithmetic semantics or
// change an op's arity (arity is a fixed property of the operation itself,
// not a hardware-configurable knob).
struct FuConfig {
  struct Entry {
    int latency;
  };
  std::unordered_map<std::string, Entry> ops;  // mnemonic -> entry

  bool allows(const std::string& mnemonic) const { return ops.count(mnemonic) != 0; }
};

// Throws LoadError on a missing file, a malformed line, a duplicate
// mnemonic, an out-of-range latency, or a mnemonic not recognized by
// alu_ops.h's op table.
FuConfig load_fu_config(const std::string& path);
