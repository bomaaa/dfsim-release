# Cycle-Accurate Elastic Dataflow Simulator — Implementation Spec

**Audience:** an engineer/agent implementing this from scratch in C++, with no other context.
**Status:** architecture is fixed by the decisions in this document; implementation is not started yet.

---

## 1. Purpose and scope

Build a cycle-accurate, discrete-time simulator for a static dataflow architecture. The simulator reads
a graph description in Graphviz DOT format, builds an internal elastic (latency-insensitive, valid/ready
handshake) network of 32-bit datapath nodes, and simulates it clock cycle by clock cycle until the graph
drains, producing one output file per sink.

This is a from-scratch, single-binary C++17 (or later) command-line tool. No GUI, no waveform viewer is
required for v1 (a VCD trace hook is listed as an optional extension in §10).

---

## 2. Core concepts

### 2.1 Elastic handshake

Every edge in the graph is a **32-bit elastic channel**: `data[31:0]`, `valid`, `ready`. A transfer occurs
on an edge in a given cycle iff `valid && ready` are both true *as evaluated for that cycle*. `valid` is
driven by the producer (source side of the edge) and only depends on producer state. `ready` is driven by
the consumer (destination side of the edge) and only depends on consumer state and *its own* downstream
readiness. Neither side may retract `valid` or `ready` within a cycle once asserted for that cycle (no
mid-cycle glitching — see §5 for how this is enforced computationally).

### 2.2 The single reusable primitive: Elastic Register (ER)

Every stateful node in this simulator (Source, Buffer, FIFO slot, and each ALU/FPU pipeline stage) is
built out of one primitive, the **Elastic Register (ER)**, capacity 1:

State: `occupied : bool`, `data : uint32_t`.

```
valid_out            = occupied
ready_in             = !occupied || (occupied && ready_out)     // ready_out = downstream neighbor's ready_in
fired_in             = valid_in && ready_in
fired_out            = valid_out && ready_out

next.occupied        = fired_in ? true : (fired_out ? false : occupied)
next.data (if fired_in) = data_in
```

This is the standard **non-transparent elastic buffer**: it never combinationally bypasses input to
output (minimum latency through one ER is exactly 1 cycle), but it *can* accept a new item on the same
cycle it drains the old one (`fired_in && fired_out` both true), so a chain of ERs sustains full
throughput of 1 token/cycle — this is what "pipelined, accepts a new operand pair every cycle" (the
chosen ALU model, §2.4) requires.

An **N-deep FIFO** (used for `type=buffer` nodes with `depth>1`, §4) generalizes this with an occupancy
count and circular buffer instead of a single `occupied` bit:

```
valid_out  = count > 0
ready_in   = count < N || (count == N && fired_out)
next.count = count + (fired_in?1:0) - (fired_out?1:0)
```

`depth=1` is exactly the ER above. **Implement the ER as the N=1 special case of one generic FIFO class**
rather than as two separate classes — this keeps Buffer, ALU pipeline stages, and Source's internal slot
all instances of one component.

### 2.3 Nodes with no state

- **Fork** is purely combinational, 0 cycles of latency, no internal state:
  ```
  valid_out[i] = valid_in                for all i in outputs
  ready_in     = AND over i of ready_out[i]
  data_out[i]  = data_in                 for all i, same cycle
  ```
  Fork only fires (consumes its input) when **all** N outputs are simultaneously ready.

- **Sink** has trivial state (a byte offset / line counter into its output file) but exerts no
  backpressure: `ready_in = 1` always. On `fired_in` it formats and appends `data_in` to its output file
  (§4.4) and increments its received-count.

### 2.4 No separate Join node

Per the confirmed design decision, there is **no explicit Join primitive**. Binary ALU/FPU nodes have two
independent input ports, each individually valid/ready; the operator's own firing rule
(`fire = valid_a && valid_b && ready_out`) *is* the synchronization — this is what "join" meant. Do not
implement a `JoinNode` class. A DOT graph should never reference `type=join`; the loader must reject it
with a clear "join is not a supported node type; binary ALU nodes synchronize their own operands" error
(mistakes here are likely if someone copies an older sketch of the graph).

### 2.5 ALU/FPU nodes: pipelined, per-op configurable latency

Each ALU/FPU node has a fixed **latency `L` (cycles) determined by its op**, and internally is a chain of
`L` chained ERs (see §2.2), so:

- Cycle it accepts both operands (`fire`): compute `result = f(a, b)` (or `f(a)` for unary ops)
  **immediately** and inject it into stage 0 of the internal `L`-deep pipeline. The result value itself
  never changes as it moves down the chain — only its position (cycle count) does.
- The chain of ERs gives correct backpressure: if the consumer downstream stalls, the pipeline stalls
  from the tail backward, stage by stage, exactly like the generic FIFO/ER chain, and — because each
  stage is an independent ER — the unit still accepts a new `(a,b)` pair on any cycle stage 0 is free,
  even while earlier results are still draining. This satisfies "fully pipelined."
- **`L` must be ≥ 1 for every op**, enforced at config-load time (§6.1). This guarantees every ALU/FPU
  node also acts as a loop-breaking registered element, same as a Buffer (relevant to the
  combinational-loop check in §6.2).
- Latency values are look-up-table defaults per op (§4.3), with an optional per-node `latency=`
  DOT attribute override (still must be ≥1).

### 2.6 Source: file-fed Elastic Register

`Source` behaves like an ER whose *producer* is the input file instead of an upstream edge:

```
each cycle, before computing ready/valid for this node's output:
  if !occupied && file has a next line:
      load next 32-bit value into data, occupied = true, advance file cursor
  (this refill check happens once per cycle, at the same point an ER would
   accept fired_in — i.e. it is subject to the same "occupied" gating, so a
   source is never more than 1 token ahead of what's been consumed)
valid_out = occupied
ready_out is not applicable (no input side)
on fired_out: occupied = false (refill check above will refire next cycle if more lines remain)
```

No looping/repeat of the file (confirmed decision): once the file is exhausted and the last loaded value
has drained, `valid_out` stays `0` forever — this is how the source signals "done" to the termination
check in §6.3.

---

## 3. Node type summary

| Node type | DOT `type=` | Inbound edges | Outbound edges | Internal state | Latency |
|---|---|---|---|---|---|
| Source | `source` | 0 | exactly 1 | 1-slot ER, file cursor | 0 extra (ER semantics) |
| Sink | `sink` | exactly 1 | 0 | file writer, counter | n/a, always ready |
| Buffer/FIFO | `buffer` | exactly 1 | exactly 1 | N-slot FIFO (N=`depth`) | ≥1 cycle, registered |
| Fork | `fork` | exactly 1 | ≥2 | none (combinational) | 0 cycles |
| ALU/FPU | `alu` | 1 (unary) or 2 (binary) | exactly 1 | `L`-deep ER pipeline | `L` cycles (op-dependent, ≥1) |

Fan-out (out-degree > 1) is **only** legal on a `fork` node. Fan-in (in-degree > 1) is **only** legal on a
binary `alu` node (exactly 2 inbound edges, distinguished as operand A / operand B — see §4.3 on port
naming). All other structural combinations are graph-validation errors (§6.2).

---

## 4. DOT input format

### 4.1 Node attributes

All nodes are declared as ordinary DOT nodes with a required `type` attribute:

```dot
digraph example {
  src0   [type=source, file="in0.hex"];
  buf0   [type=buffer, depth=4];
  add0   [type=alu, op=add];
  fadd0  [type=alu, op=fadd, latency=2];   // optional override of the op's default latency
  fk0    [type=fork];
  snk0   [type=sink, file="out0.hex"];

  src0 -> add0 [port=a];
  buf0 -> add0 [port=b];
  add0 -> fk0;
  fk0  -> snk0;
  fk0  -> buf0;                             // e.g. a feedback edge; the graph MUST contain
                                             // >=1 registered node (buffer or alu) in every cycle
}
```

Required/optional attributes per type:

| `type=` | Required attrs | Optional attrs |
|---|---|---|
| `source` | `file` (path to input hex file) | — |
| `sink` | `file` (path to output hex file) | `expect_count` (int; if set, warn if received count differs at drain) |
| `buffer` | — | `depth` (int ≥1, default `1`) |
| `fork` | — | — |
| `alu` | `op` (must be one of §4.3's mnemonics) | `latency` (int ≥1, overrides the op's default) |

### 4.2 Edge attributes and operand ports

Edges are ordinary `a -> b` DOT edges. Only one attribute is meaningful: `port`, used **exclusively** on
edges feeding a *binary* ALU/FPU node, with value `a` or `b`, to disambiguate operand order for
non-commutative ops (`sub`, `div`, `fsub`, `fdiv`). Both `port=a` and `port=b` must be present exactly
once each on a binary ALU node's two inbound edges — the loader rejects a binary ALU node with a missing
or duplicated port. `port` is not used and must not be set anywhere else. Edges into unary ALU nodes,
buffers, forks, and sinks need no attributes.

### 4.3 Op table

Bit-pattern typing rule: `add/sub/mul/div/and/or/xor/not` interpret the 32-bit payload as **two's-complement
int32**; every `f`-prefixed op interprets it as **IEEE-754 binary32** via bit-reinterpretation
(`std::bit_cast` or equivalent — never through a numeric conversion, since the wire carries a raw pattern).

| Mnemonic | Arity | Type | Semantics | Default latency (cycles) |
|---|---|---|---|---|
| `add` | 2 | int32 | `a + b` (wraps, no overflow trap) | 1 |
| `sub` | 2 | int32 | `a - b` | 1 |
| `mul` | 2 | int32 | `a * b` (low 32 bits of product) | 2 |
| `div` | 2 | int32 | `a / b`, truncating | 8 |
| `and` | 2 | int32 | `a & b` | 1 |
| `or`  | 2 | int32 | `a \| b` | 1 |
| `xor` | 2 | int32 | `a ^ b` | 1 |
| `not` | 1 | int32 | `~a` | 1 |
| `fadd` | 2 | float32 | IEEE-754 add | 2 |
| `fsub` | 2 | float32 | IEEE-754 sub | 2 |
| `fmul` | 2 | float32 | IEEE-754 mul | 3 |
| `fdiv` | 2 | float32 | IEEE-754 div | 10 |
| `fexp` | 1 | float32 | e^a | 12 |
| `fsqrt` | 1 | float32 | sqrt(a) | 8 |
| `flog` | 1 | float32 | natural log(a) | 12 |
| `fsin` | 1 | float32 | sin(a) | 12 |
| `fcos` | 1 | float32 | cos(a) | 12 |
| `ftan` | 1 | float32 | tan(a) | 12 |

These default latencies are placeholders reflecting rough int/float/transcendental cost tiers, not a
target device's real numbers — treat the whole column as easily overridden per node (`latency=`) or edited
centrally in one config table in code; do not hand-tune per-callsite.

**Error/domain-value policy (must be explicit, not left to C++ UB):**
- Integer `div`/`mod`-like case, divisor `b == 0`: this is undefined behavior in C++ if computed directly.
  The simulator must check for it explicitly before computing and **abort the run with a fatal
  diagnostic** naming the node, cycle number, and both operand values. Do not silently produce 0 or -1.
- Float ops (`fdiv` by 0, `fsqrt` of negative, `flog` of ≤0, etc.): let IEEE-754 semantics apply naturally
  (produces `inf`/`NaN` via `<cmath>`/hardware float ops) and propagate the resulting bit pattern
  downstream like any other value — do not special-case these into a fatal error, since NaN/inf are
  well-defined, valid 32-bit payloads under this simulator's "value is just a bit pattern" model.

### 4.4 Source/sink hex file format

Plain text, one 32-bit value per line, each line exactly 8 hex digits, upper- or lower-case, **no `0x`
prefix**, no separators. Example (3 values):

```
3F800000
C0490FDB
00000000
```

For int32 values this is the two's-complement bit pattern written as unsigned hex (e.g. `-1` is
`FFFFFFFF`); for float32 values it is the IEEE-754 bit pattern. The file itself carries no type tag — the
consuming ALU node's `op` determines interpretation. Blank lines and lines beginning with `#` are skipped
(comments/spacing allowed for hand-authored test vectors); any other malformed line is a load-time fatal
error naming the file and line number. Sink files are written in the same format, one line per received
value, in arrival order, flushed as written (not buffered to end-of-run) so a partial run's output is
still inspectable.

---

## 5. Per-cycle evaluation algorithm

Each clock cycle is evaluated in three strictly ordered phases. **No node's C++ code should ever be
written to "just compute forward" imperatively** — follow this structure exactly, or ready/valid
dependencies will be evaluated with stale data and produce cycle-count bugs that are painful to debug
later.

### Phase A — valid forward propagation (single pass, no iteration needed)

Every node's `valid_out` is a pure function of its **own current state only** (§2 formulas) except Fork,
whose `valid_out[i]` is just its upstream's `valid_out` (already known once the upstream is evaluated).
Because state is fixed at the start of the cycle (previous cycle's committed values) and Fork cannot
appear in a cycle without an intervening stateful node (enforced by §6.2's validation), this has **no
circular dependency** — a single pass over nodes in any order that respects "Fork after its upstream" is
sufficient. In practice: precompute a topological order over the graph with edges *cut at every stateful
node's output* once, at load time (§6.1), and walk it in that order every cycle.

### Phase B — ready backward propagation (fixed-point iteration)

Unlike `valid`, a node's `ready_in` can depend on a neighbor's `ready_in`, which can — across a feedback
loop that is entirely full (`occupied`/`count==N` everywhere around the loop) — depend back on itself.
This is not a bug to design around per-graph; solve it generically:

1. Initialize `ready_in` optimistically to `1` for every node/port.
2. Repeat, for every node, recomputing `ready_in` from the formulas in §2 (using each neighbor's
   **current** `ready_in` value from this iteration) —
3. — until no value changes in a full pass, or until `|V|` passes have run.
4. If still changing after `|V|` passes, this is an internal simulator bug (the formulas are provably
   monotonically decreasing over a finite boolean lattice, so `|V|` passes is a mathematical upper bound
   on convergence) — treat as a fatal assertion failure, not a silent fallback.

This always converges (monotonic decreasing lattice, finite) and correctly resolves the "fully-occupied
loop legitimately has all readies = 0" case without special-casing it.

### Phase C — commit (state update)

Using the `fired_in`/`fired_out` values now fully settled from phases A+B, update every stateful node's
state per §2's `next.*` equations simultaneously (i.e., compute all `next` values first from the settled
phase A/B results, *then* write them all — never update one node's state and let a later node in the same
cycle read the *new* state; that would make results order-dependent). Also: advance Source file cursors
per §2.6, and have Sinks write out any `fired_in` value.

### 5.1 Cycle counter and tracing hook

Increment a global `cycle` counter after Phase C. Optionally (v1.1, not required for first pass) emit a
per-cycle trace line (`cycle, node, valid, ready, data`) behind a `--trace` flag for debugging — keep this
decoupled from the core loop (an observer/callback list), not woven into node classes.

---

## 6. Graph loading and validation

### 6.1 Load-time checks (fatal on failure, with a clear message naming the offending node/edge)

- Every node has a recognized `type`.
- Attribute presence/types per §4.1 (e.g. `alu` nodes have a recognized `op`; `buffer` depth, if present,
  parses as int ≥1; `latency` overrides, if present, parse as int ≥1).
- Structural fan-in/out rules from §3 (out-degree>1 ⇒ must be `fork`; in-degree>1 ⇒ must be binary `alu`
  with exactly 2 inbound edges).
- Binary `alu` nodes have exactly one `port=a` and one `port=b` inbound edge (§4.2).
- `source`/`sink` referenced files: source file must exist and be readable and non-empty (a source with
  zero lines is legal but should log a warning, since it never produces anything); sink file's directory
  must be writable (fail fast rather than discovering this after cycle 10,000).
- No `type=join` or any other unrecognized type (explicit friendly error per §2.4).

### 6.2 Combinational-loop check

Compute strongly connected components (SCC, e.g. Tarjan's algorithm) over the **node graph** (not the
signal graph). For every SCC of size > 1, or a self-loop edge, verify it contains at least one stateful
node (`source`, `buffer`, or `alu` — anything with `L`/`depth` ≥ 1 per §2); `fork` alone cannot satisfy
this. If a cycle contains only `fork` nodes (impossible in practice since fork needs an upstream, but
check anyway) or is otherwise all-combinational, reject at load time with the offending node list — this
is the single most valuable validation check in the whole tool, since a combinational loop would otherwise
manifest as Phase B failing to converge deep into a run, which is a much worse debugging experience than a
load-time rejection.

### 6.3 Termination condition (confirmed: drain-based with a safety net)

After each cycle's Phase C, check:

```
all_sources_exhausted = every Source has (file cursor at EOF) && (!occupied)
no_tokens_in_flight   = every node in the graph currently has valid_out == false
                        (equivalently: every stateful node has occupied==0 / count==0)
```

Stop the run when `all_sources_exhausted && no_tokens_in_flight` holds for one full cycle (checking once,
right after commit, is sufficient — there's no scenario where a token reappears with all sources
exhausted and everything drained, given the model in §2). Additionally accept a `--max-cycles N` CLI
option (§7); if reached before natural drain, stop and report it as a likely **deadlock or livelock**,
printing which nodes still show `valid_out==true` or `occupied==true` at that point (this list is exactly
the debugging information a user needs). Default `--max-cycles` should be generous but finite (e.g.
10,000,000) so a genuinely stuck run doesn't spin forever unnoticed — never make it infinite by default.

---

## 7. Suggested C++ architecture

This section is a recommendation, not a rigid mandate — the implementing agent may deviate for good
reason, but should default to this shape since it maps directly onto §2–§6.

### 7.1 Class sketch

```
class Channel {              // one elastic edge; owns nothing, just a wire bundle
  uint32_t data;
  bool valid, ready;         // recomputed every cycle in Phases A/B
};

class Node {                 // abstract base
  virtual void propagate_valid()  = 0;   // Phase A
  virtual void propagate_ready()  = 0;   // Phase B, called repeatedly until fixed point
  virtual void commit()           = 0;   // Phase C
  virtual bool is_stateful() const = 0;  // for SCC/loop validation
};

class ElasticFifo : public Node { ... };     // generic N-slot primitive, §2.2; depth=1 IS Buffer
class SourceNode  : public Node { ... };     // wraps one ElasticFifo(depth=1) + file reader
class SinkNode    : public Node { ... };     // trivial, always ready
class ForkNode    : public Node { ... };     // combinational, §2.3
class AluNode     : public Node {            // owns L chained ElasticFifo(depth=1) stages internally
  std::vector<ElasticFifo> pipeline;
  uint32_t compute(uint32_t a, uint32_t b) const; // dispatch on op
};

class Graph {                 // owns all Nodes + Channels, adjacency, load-time validation (§6.1, §6.2)
  static Graph load_from_dot(const std::string& path);
  std::vector<Node> topo_order_for_valid_pass;   // precomputed once, §5 Phase A
};

class Simulator {
  void run(Graph&, uint64_t max_cycles);   // the §5 phase A/B/C loop + §6.3 termination check
};
```

### 7.2 Suggested file layout

```
src/
  dot_parser.{h,cpp}       // DOT -> in-memory node/edge attribute lists (consider a small
                            // hand-rolled recursive-descent parser; full libcgraph is overkill
                            // for this restricted attribute-only dialect)
  graph.{h,cpp}             // Graph, validation (§6.1, §6.2)
  node.h                    // abstract Node interface
  elastic_fifo.{h,cpp}      // the one reusable primitive (§2.2)
  source_node.{h,cpp}
  sink_node.{h,cpp}
  fork_node.{h,cpp}
  alu_node.{h,cpp}          // + alu_ops.{h,cpp} for the op table/dispatch (§4.3)
  simulator.{h,cpp}         // Phase A/B/C loop, termination (§5, §6.3)
  trace.h                   // optional observer hook (§5.1)
  main.cpp                  // CLI (§8)
tests/
  ...                       // see §9
```

### 7.3 A note on the DOT parser

Full Graphviz DOT grammar (subgraphs, HTML labels, etc.) is unnecessary here — the accepted dialect is
just: a `digraph` block, plain node declarations with `key=value` attribute lists, plain `a -> b` edges
with optional `key=value` attribute lists, `//` and `/* */` comments. Hand-writing a small parser for this
subset is both faster to build and easier to give precise error messages from (file/line) than adopting a
full third-party DOT library; do not reach for one unless significantly more of the DOT grammar turns out
to be needed later.

---

## 8. CLI interface

```
dfsim --graph <path.dot> [--max-cycles N] [--trace out.csv] [--verbose] [--quiet]
```

- `--graph` (required): path to the DOT file.
- `--max-cycles` (optional, default per §6.3): deadlock/livelock safety net.
- `--trace` (optional): if given, write the per-cycle trace described in §5.1 to this CSV path.
- Exit codes: `0` = drained normally; `1` = load/validation error (§6.1/§6.2, message to stderr); `2` =
  max-cycles reached without draining (treat as likely deadlock, message to stderr listing stuck nodes);
  `3` = fatal runtime error (e.g. integer divide-by-zero per §4.3).
- On successful drain, print to stdout a one-line summary per sink: name, file, tokens written, and the
  total cycle count.

---

## 9. Testing and verification plan

Build these as actual checked-in test graphs + expected outputs, not just described — they double as the
implementing agent's own correctness proof and as regression tests.

1. **Straight pipe**: `source -> buffer(depth=1) -> sink`. 5 known input values. Verify each value appears
   at the sink exactly 1 cycle after the source emits it (confirms basic ER timing), and the run drains in
   exactly `5 + 1` cycles.
2. **Single ALU, known latency**: `source -> alu(op=add, latency=3) [port=a], source2 -> ... [port=b] ->
   sink`. Hand-computed expected sums and exact arrival cycle (`max(source-ready cycle) + 3`).
3. **Back-to-back throughput**: same as #2 but with `latency=1` and a long input stream (e.g. 1000 values
   per source) — assert the ALU accepts a new operand pair *every* cycle once both sources are streaming
   (i.e., verify the "fully pipelined" property, not just single-token latency).
4. **Fork fan-out with unequal backpressure**: `source -> fork -> {sink_a, sink_b via buffer(depth=1)}`
   where `sink_b`'s path is deliberately slower/blocked; verify Fork correctly stalls `source` (does not
   drop or duplicate incorrectly) until both branches can accept.
5. **Feedback loop / accumulator**: a graph with a genuine cycle (e.g. `alu(op=add) -> buffer(depth=1) ->
   fork -> {sink, back to alu's port=b}`, `port=a` fed by a source) implementing a running sum; verify
   against a hand/Python-computed reference sequence. This is the key test of §5 Phase B's fixed-point
   convergence on real feedback, not just the load-time loop-freedness check.
6. **Load-time rejection tests** (each should exit code 1 with a specific message): a node with out-degree
   2 that isn't a `fork`; a binary `alu` missing a `port=b` edge; a `type=join`; an all-combinational cycle
   (e.g. two `fork` nodes wired into each other, which is already structurally impossible per fan-in
   rules, so instead construct the minimal valid case that would be all-combinational if it existed, to
   confirm the SCC check fires — or simplest, confirm it does *not* falsely reject a valid loop that *does*
   contain a buffer).
7. **Divide-by-zero fatal path**: integer `div` node fed a literal `0` on `port=b`; verify exit code 3 and
   a diagnostic naming the node and cycle.
8. **Float domain values pass through, not fatal**: `fsqrt` fed a negative float32 bit pattern; verify the
   run completes normally (exit 0) and the sink receives the IEEE-754 NaN bit pattern.
9. **Deadlock detection**: construct a graph that cannot drain (e.g. a fully-occupied feedback loop with no
   sink able to ever accept, deliberately, or a source that never gets a `ready`) with `--max-cycles`
   deliberately small; verify exit code 2 and that the stuck-node list actually names the right nodes.

Unit-test the `ElasticFifo` primitive in complete isolation first (drive `valid_in`/`ready_out` directly
across many cycles, assert `occupied`/`count`/`ready_in`/`valid_out` at each step) before wiring it into
any node — nearly every timing bug elsewhere in the simulator will actually be a bug in this one class, so
get it airtight early.

---

## 10. Explicitly out of scope for v1 (extension points, do not build now)

- VCD or other waveform export (the `--trace` CSV in §8 covers debugging needs for v1).
- Dynamic/data-dependent control flow (predicated execution, conditional branches/merges) — this spec is
  static dataflow only, matching the original requirements.
- Multi-bit-width datapaths (everything is fixed 32-bit).
- Energy/area/power modeling.
- Any node type beyond source/sink/buffer/fork/alu (e.g. no separate "constant" node — if needed later, it
  can be modeled as a `source` whose file has one line, though note the current model does *not* loop the
  file, so a true repeating constant would need that decision revisited).

---

## 11. Open items the implementing agent should flag back rather than guess on

- Whether `mul`'s int32 semantics should saturate/trap on overflow instead of silently truncating to the
  low 32 bits (spec above picks silent truncation, matching typical ALU behavior, but confirm before
  building if it matters for the target use case).
- Whether sink `expect_count` mismatches (§4.1) should be a warning (as specced) or a hard failure.
- Final default latency numbers in §4.3 are placeholders — confirm against whatever real device or ISA
  this is meant to approximate before treating them as anything other than "reasonable-looking defaults."
