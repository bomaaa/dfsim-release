#pragma once
#include <cstdint>

// Per-axis loop config for AddressGenerator, named after the real AG
// tile's own config fields: `dim` is this axis's trip-count-style bound
// (the axis wraps once its running index would reach/exceed `dim`), `inc`
// is the per-step stride added to the index each access, `ld` ("leading
// dimension") is the address-formula multiplier for this axis's index,
// `start` is both the initial value and the value the axis resets to on
// wrap. A degenerate/unused axis should be left at the default
// DimCfg{1,1,0,0} (one no-op pass contributing 0 to the address, wrapping
// through immediately) -- NOT dim=0, which AddressGenerator does not
// defend against (see "Validation" below).
struct DimCfg {
  uint32_t dim = 1;
  uint32_t inc = 1;
  uint32_t ld = 0;
  uint32_t start = 0;
};

// Ports the address-generation semantics of the real AG tile's
// three-nested-loop iterator (X innermost/fastest, Z outermost) -- the
// tile's IterX/Y/Z FSM and byte-addressed formula
// (addr = (IterX*LdX + IterY*LdY + IterZ*LdZ) * word_bytes + base) -- but
// deliberately NOT the bit-exact RTL FSM. Two things are intentionally
// different, both confirmed necessary by hand-tracing the RTL's own logic
// against non-unit `inc`/`start` values before writing this class:
//
//  1. The RTL's carry into the next axis is *deferred* by one access (it
//     decides "did X just wrap" using the SAME cycle's pre-update IterX
//     value it also uses to gate the completion check), which produces a
//     real boundary case where an access can be issued with an
//     already-out-of-range index on the exact cycle completion is
//     detected. This class carries into the next axis *immediately*
//     inside advance(), in the same call that detects the wrap -- no
//     access is ever issued with an out-of-range index.
//  2. Completion is a `done_` flag latched exactly once, the first time
//     the outermost (Z) axis itself wraps -- not a live recomputation of
//     "are all three axes simultaneously at-or-past their own bound"
//     (which cannot distinguish a genuinely-finished sweep from having
//     just wrapped back to Start on an inner axis, and does not
//     generalize to inc != 1 in the first place).
//
// Both changes are a deliberate simplification over the literal RTL
// wording, not an oversight -- dfsim's model only needs an equivalent
// address sequence and completion signal, not a cycle-exact port of the
// real FSM (see the project's memory-mapped-IO plan).
class AddressGenerator {
 public:
  AddressGenerator(DimCfg x, DimCfg y, DimCfg z, uint32_t base, uint32_t word_bytes = 4)
      : x_(x),
        y_(y),
        z_(z),
        base_(base),
        word_bytes_(word_bytes),
        iter_x_(x.start),
        iter_y_(y.start),
        iter_z_(z.start) {}

  // Latches true the first time the outermost axis completes its one full
  // wrap (i.e. after exactly the intended total number of accesses has
  // been advance()'d past). Stays true forever after (no re-arming -- this
  // class only ever models one static sweep).
  bool done() const { return done_; }

  // Byte address for the CURRENT (not-yet-advanced) iteration.
  // Precondition: !done() -- like ElasticFifo's front(), this is a
  // precondition, not a runtime-checked error (see elastic_fifo.h).
  uint32_t current_addr() const {
    return (iter_x_ * x_.ld + iter_y_ * y_.ld + iter_z_ * z_.ld) * word_bytes_ + base_;
  }

  // Applies exactly one successful-access step: advances X by IncX; if X
  // has reached/passed DimX, wraps it to StartX and carries into Y (same
  // call); if Y also wraps, carries into Z; if Z also wraps, latches
  // done_. Precondition: !done().
  void advance() {
    iter_x_ += x_.inc;
    if (iter_x_ >= x_.dim) {
      iter_x_ = x_.start;
      iter_y_ += y_.inc;
      if (iter_y_ >= y_.dim) {
        iter_y_ = y_.start;
        iter_z_ += z_.inc;
        if (iter_z_ >= z_.dim) {
          iter_z_ = z_.start;
          done_ = true;
        }
      }
    }
    issued_++;
  }

  // Introspection only (--stats).
  uint64_t total_accesses_issued() const { return issued_; }

 private:
  DimCfg x_, y_, z_;
  uint32_t base_, word_bytes_;
  uint32_t iter_x_, iter_y_, iter_z_;
  bool done_ = false;
  uint64_t issued_ = 0;
};
