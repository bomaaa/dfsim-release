# AGENTS.md

Guidance for coding agents and contributors working on dfsim (Discrete
Fabric Simulator for Impatient Mappers). README.md describes what the
simulator does and how to use it, and `docs/design-spec.md` is the original
design spec the code cites by section number (e.g. "§2.3"); this file
covers what you need to work *on* the codebase without breaking its
invariants.

## What this project is

`dfsim` is a cycle-accurate, discrete-time simulator for elastic
("latency-insensitive") dataflow graphs — the kind of valid/ready-handshake
compute fabric a CGRA (Coarse-Grained Reconfigurable Array) implements. It
reads a graph in a small DOT dialect (either the project's own, or a
CGRA-ME mapped-and-routed netlist), simulates it exactly cycle by cycle, and
reports timing/throughput statistics. Pure C++17 with zero required external
dependencies, built with a plain Makefile; one OPTIONAL dependency
(Ramulator2, a real DRAM timing backend for `--io-config`'s `region ...
timing=ramulator`, vendored as the `thirdparty/ramulator2` git submodule) is
opt-in via `WITH_RAMULATOR=1` and otherwise doesn't affect the default
build at all.

## Build & test

```sh
make            # build ./dfsim
make test       # build, then run the full regression suite (tests/run_tests.sh)
make clean      # remove build/ and dfsim

# Optional Ramulator2 backend (needs the submodule, a C++20 compiler, CMake):
git submodule update --init
make ramulator                        # build thirdparty/ramulator2/libramulator.so
make WITH_RAMULATOR=1                 # build ./dfsim linked against it
make WITH_RAMULATOR=1 test-ramulator  # run tests/run_ramulator_tests.sh
```

**Always run `make test` after any change**, including changes that look
purely additive (e.g. a new `--stats` counter, a new CLI flag). The suite is
the actual spec: it encodes hand-verified cycle counts, expected
backpressure/deadlock behavior, and byte-exact output comparisons, several
against an independent Python reference interpreter. A change that doesn't
alter the recorded behavior of every existing test should leave all of them
green; if it doesn't, that's a real regression, not test flakiness — this is
a deterministic simulator with no timing-dependent or randomized behavior
except where `--seed` explicitly controls it.

When adding a new feature, add a new check to `tests/run_tests.sh` in the
same style as the existing ones (`expect_exit`, `check_file`, or a
hand-rolled block with `PASS=$((PASS + 1))` / `FAIL=$((FAIL + 1))` — see the
tail of the file for the most recent pattern, the `--stats` checks). Prefer
extending an existing small fixture directory (`tests/NN_.../`) over
inventing a new one unless the scenario is genuinely new.

## Repository layout

```
src/                  all simulator source (see README.md's "How it works"
                       for the architecture)
tests/
  run_tests.sh         the regression suite (source of truth for behavior)
  NN_description/      one fixture directory per scenario: small
                       hand-authored .dot graphs + .hex input files, plus a
                       few real CGRA-ME mapped netlists (14, 17, 18)
  *_test.cpp           standalone unit/regression tests built and run
                       directly by run_tests.sh, not through dfsim's CLI:
                       fork_chain_test (Fork drain timing), elastic_fifo_test,
                       addr_gen_test (memory-mapped IO's address
                       sequencing), mem_node_test (MemLoadNode/MemStoreNode,
                       including same-cycle shared-region ordering and
                       out-of-order completion re-sequencing via a fake
                       IMemoryTimingModel -- no Ramulator2 needed),
                       primitives_test (the selectable primitive
                       implementations of src/primitives.h and preset
                       parsing)
  27_primitives/ .. 30  presets and impl= overrides, an upstream CGRA-ME
                       (`fpunit`) netlist under every preset, a
                       const-fed buffer that must drain, role=reg
  run_ramulator_tests.sh  Ramulator2-specific suite, NOT part of `make test`
                       -- only run via `make WITH_RAMULATOR=1 test-ramulator`,
                       which skips gracefully without the built submodule
  ramulator_timing_model_test.cpp  RamulatorTimingModel unit test (real
                       backend round trip + backpressure), run only by
                       run_ramulator_tests.sh
  ramulator_power_test.cpp  DfsimPower Ramulator2 plugin unit test
                       (src/ramulator_power_plugin.cpp: DRAM command counts
                       and active/idle cycles for energy estimates), run only
                       by run_ramulator_tests.sh
  24_mem_ramulator_timing/  end-to-end fixture asserting row-conflicting
                       addresses take strictly more cycles than row hits
  25_mem_caches/       two coalescing caches sharing one region through the
                       link arbiter (near vs. far link), run only by
                       run_ramulator_tests.sh
  26_program/          program mode (--system/--program): DMA into a
                       scratchpad, two accumulating launches, DMA out; run
                       by run_tests.sh
  line_timing_model_test.cpp, link_arbiter_test.cpp, spm_timing_model_test.cpp
                       unit tests of the coalescing cache, the cache-to-
                       region link arbiter and the scratchpad timing model,
                       built and run by run_tests.sh
calibration/          dfsim presets vs traces recorded from each fabric's
                       RTL (golden_rtl.txt); `make check` per directory,
                       run by run_tests.sh, needs no RTL tools
scripts/              standalone Python/Make utilities around dfsim and
                       CGRA-ME (see README.md's "Tools" table)
configs/              --fu-config files for specific PE variants, and
                       ramulator_<std>.py authoring scripts + their exported
                       .yaml (regenerate with `make ramulator-configs`)
benchmarks/           real kernels as raw DFG + CGRA-ME mapped netlist pairs
                       (no .hex inputs; use --random-inputs). Not part of the
                       automated suite
docs/design-spec.md   the original design spec (plus several documented
                       extensions beyond it in the code)
thirdparty/ramulator2/  Ramulator2 git submodule (MIT, CMU-SAFARI); built
                       independently of dfsim's own objects via `make ramulator`
tmp/                  scratch output written by run_tests.sh; not source
build/                object files + .d files, one subdirectory per build
                       mode (build/default/, build/ramulator/); not source
```

## Code style and conventions already established in this codebase

- **Comments explain WHY, never WHAT.** Every existing comment in `src/`
  either cites the spec section it implements, explains a non-obvious
  invariant, or documents a deliberate deviation from a naive
  implementation (and why the naive version was wrong — several such
  comments reference a specific bug that motivated the current code, e.g.
  `fork_node.h`'s `has_token()`). Match this style: don't add comments that
  restate what a line of code obviously does.
- **No speculative abstraction.** Every node type is a concrete class
  implementing `Node` directly; there is no intermediate base class for
  "stateful nodes" or similar, even though several share the
  `ElasticFifo`-backed pattern — `ElasticFifo` itself is the one reusable
  primitive, composed rather than inherited. Follow this precedent: don't
  introduce a shared base class for two node types unless a third
  concretely needs it too.
- **Validation lives at load time, not at simulation time.** Every
  structural rule (fan-in/fan-out counts, recognized opcodes, combinational
  loops, attribute types/ranges) is checked once while building the
  `Graph`, throwing `LoadError` with a specific, actionable message naming
  the offending node. `Simulator::run` assumes a `Graph` it receives is
  already fully valid — don't add defensive checks inside the per-cycle
  loop for anything load-time validation already guarantees.
- **Shared logic across the two DOT dialects lives in its own file**, not
  duplicated between `graph.cpp` (raw dialect) and `mapped_graph.cpp`
  (CGRA-ME dialect): `topology.cpp` (combinational-loop check + Phase-A
  topo order) and `hex_file.cpp` (input-file parsing) are both used
  identically by both loaders specifically so the two dialects can never
  silently drift apart on shared behavior. If you need the same logic in
  both loaders, factor it out the same way rather than copying it.
- **New per-node statistics go through `Node::collect_stats`, not new
  public getters.** `StatsRecorder`/`StatsCollector` (`src/stats.h/.cpp`)
  intentionally reach into each node's *private* state via a virtual
  callback the node itself implements, rather than exposing that state
  publicly for an outside class to inspect. Follow this pattern for any new
  per-node statistic.
- **`stats.h` must never be `#include`d from a node header**, only from
  the corresponding `.cpp`. `stats.h` includes `graph.h`, which itself
  includes every node header directly — including it back from a node
  header creates a cycle. `node.h` only forward-declares `class
  StatsRecorder;`. This is why `ConstNode::collect_stats` (otherwise a
  fully header-only class) is defined out-of-line in `const_node.cpp`
  instead of inline in `const_node.h` — follow that precedent for any
  other currently-header-only node type that needs a stats override.
- **New per-cycle observation hooks are `TraceObserver` implementations**,
  not new special-cased calls inside `Simulator::run`. `CsvTraceSink`,
  `VcdTraceSink`, and `StatsCollector` are all just entries in a
  `std::vector<TraceObserver*>` that the simulation loop iterates blindly;
  adding a new one should never require touching `simulator.cpp`.
- **New CLI flags** follow the existing `next_arg(...)` lambda pattern in
  `main.cpp`'s argument-parsing loop; update `print_usage()`'s two usage
  lines and this project's README.md's CLI table in the same change.

## Invariants that must not be broken silently

These are easy to get subtly wrong if touched without re-reading the
relevant comment first — each one caused a real bug during development:

- **Phase order is A (valid, forward) → B (ready, backward, fixed point)
  → commit.** Never read a `Channel.ready` value during Phase A, or a
  not-yet-settled `Channel.valid` during Phase B — see `simulator.cpp` and
  the "three strictly-ordered phases" section of README.md.
- **`ForkNode` needs per-branch `sent_` bits.** A fork's `valid_out[i]`
  is *not* simply `valid_in` every cycle — see `fork_node.h`'s comment for
  the duplicate-delivery bug this fixes.
- **`ForkNode::has_token()` must always return `false`.** This looks wrong
  at a glance (a fork can clearly be mid-delivery to some branches) but is
  provably correct given Fork's own readiness rule, and reverting it
  reintroduces a real off-by-one in reported drain cycles for any chain of
  pass-through forks (`--keep-wires` mode). See the long comment in
  `fork_node.h` and `tests/fork_chain_test.cpp`, the permanent regression
  test for this specific issue.
- **An `AluNode`'s internal pipeline stages must all compute their
  `fired_in`/`fired_out`/`data_in` from pre-commit state before any of them
  are committed** (see `AluNode::commit`) — never let one stage's updated
  state leak into another stage's decision within the same cycle.
- **The combinational-loop check must run before the Phase-A topo-order
  computation**, not after — a fork-only cycle otherwise trips the topo
  builder's own internal "should be impossible" assertion instead of
  surfacing the actionable `LoadError`. See `topology.cpp`'s comment.

## Things NOT to do

- Don't add a node type's stats/tracing state as a public getter "just to
  make it easier" — route it through `collect_stats(StatsRecorder&)`
  instead (see above).
- Don't hand-roll a second FIFO/register implementation for a new node
  type — compose `ElasticFifo` the way every existing stateful node does.
- Don't skip `make test` because a change "obviously" doesn't affect
  behavior — several past regressions were exactly this kind of change.
- Don't commit build output, `dfsim`, test binaries, or `tmp/`; see
  `.gitignore`.
