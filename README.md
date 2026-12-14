# dfsim — Discrete Fabric Simulator for Impatient Mappers

dfsim is a cycle-accurate simulator for **elastic (latency-insensitive)
dataflow fabrics** — the valid/ready-handshake compute arrays that CGRAs
(Coarse-Grained Reconfigurable Arrays) implement. Give it a dataflow graph,
or a placed-and-routed CGRA netlist from [CGRA-ME](http://cgra-me.ece.utoronto.ca/),
specifically elastic_RIKEN architecture, and it simulates every handshake
cycle by cycle, computes the actual values, and tells you how many cycles
the kernel takes and where it stalls.

It's built for the impatient mapper: someone who has just produced a
mapping and wants to know *now* whether it computes the right thing and how
well it performs, in a second, not after an RTL simulation.

- **Two input dialects**: a small DOT format for hand-written or
  tool-generated dataflow graphs, and CGRA-ME mapped netlists (with their
  thousands of buffers, forks and routing nodes).
- **Exact elastic semantics**: valid/ready backpressure, N-operand joins,
  forks that never duplicate tokens, configurable FIFO depths, deadlock
  detection.
- **Real arithmetic**: int32 and IEEE-754 float32 ops (including
  single-rounded FMA), so outputs can be compared bit for bit.
- **Memory-mapped IO**: load/store tiles with a 3-level address generator,
  shared or separate memory regions, fixed-latency SRAM or real DRAM timing
  through [Ramulator2](https://github.com/CMU-SAFARI/ramulator2) (DDR4/5,
  LPDDR5, GDDR6, HBM2/3 configs included, single- and multi-channel).
- **Memory-system modeling**: line-coalescing caches in front of DRAM,
  shared through a link arbiter; banked scratchpads; accumulating stores;
  and host programs that interleave DMA transfers with kernel launches.
- **Energy estimates**: DRAM command counters from Ramulator2 and a Python
  energy/EDP model (DRAM datasheet currents, CACTI for on-chip SRAM).
- **Real stats, not just a cycle count**: per-node statistics, functional-unit
  utilization, buffer occupancy, fork imbalance, reconvergent-path analysis,
  CSV/VCD traces, and heatmap/mapping visualizations.
- **Plain C++17, no required dependencies.** Ramulator2 is optional.

## Quick start

```sh
git clone git@github.com:bomaaa/dfsim-release.git dfsim && cd dfsim
make                     # builds ./dfsim
make test                # optional: runs the regression suite

cd examples/quickstart
../../dfsim --graph graph.dot --stats
cat out.hex
```

`graph.dot` computes `out[i] = a[i] * b[i] + 1.0` on two 4-element float
streams:

```dot
digraph quickstart {
  a   [opcode=input,  file="a.hex"];
  b   [opcode=input,  file="b.hex"];
  one [opcode=const,  constVal=1065353216];   // 0x3F800000 = 1.0f
  mul [opcode=fmul];
  add [opcode=fadd];
  out [opcode=output, file="out.hex"];

  a   -> mul [port=a];
  b   -> mul [port=b];
  mul -> add [port=a];
  one -> add [port=b];
  add -> out;
}
```

The run drains in 13 cycles, the first result arriving after 10, and
`out.hex` holds `40400000 40A00000 40E00000 41100000` — 3, 5, 7, 9 as
float32.

## Building

Requirements: a C++17 compiler (g++ or clang++) and GNU Make. Python 3 is
needed only for the scripts in `scripts/` and parts of the test suite.

```sh
make            # build ./dfsim
make test       # build, then run tests/run_tests.sh
make clean      # remove build/ and ./dfsim
```

### Optional: real DRAM timing with Ramulator2

Ramulator2 is included as a git submodule in `thirdparty/ramulator2`. It
needs a C++20 compiler and CMake ≥ 3.14.

```sh
git submodule update --init           # fetch thirdparty/ramulator2
make ramulator                        # build libramulator.so (+ Python bindings)
make WITH_RAMULATOR=1                 # build ./dfsim with Ramulator2 support
make WITH_RAMULATOR=1 test-ramulator  # optional: Ramulator2-specific tests
```

The default and Ramulator2 builds keep separate object directories and both
produce `./dfsim`; switching between them always relinks, so no `make clean`
is needed. A binary built without Ramulator2 rejects a `timing=ramulator`
region with a clear error rather than silently falling back.

## Running dfsim

```
dfsim --graph <graph.dot> [options...]
dfsim --graph <mapped.dot> --mapped --orig-graph <graph.dot> [options...]
dfsim --program <prog.txt> --system <system.txt> [options...]
```

The first form simulates a graph in dfsim's own DOT dialect (see
[Writing a dataflow graph](#writing-a-dataflow-graph)). The second
simulates a CGRA-ME mapped netlist, using the original graph it was mapped
from to resolve operations, constants and IO direction (see
[Simulating CGRA-ME mapped netlists](#simulating-cgra-me-mapped-netlists)).
The third runs a host program of DMA transfers and kernel launches (see
[Host programs](#host-programs-dma-and-kernel-launches)).

| Flag | Applies to | Meaning |
|---|---|---|
| `--graph <path>` | both | Required. The graph to load. |
| `--mapped` | — | Load `--graph` as a CGRA-ME mapped netlist. |
| `--orig-graph <path>` | `--mapped` | Required with `--mapped`: the original, unmapped graph. |
| `--fifo-depth N` | `--mapped` | Depth of `bufferN` nodes without their own `depth=` (default 2). `reg` nodes take the preset's `reg_depth` (default 1). |
| `--keep-wires` | `--mapped` | Model routing nodes explicitly as zero-latency passthroughs instead of eliding them. Same cycle counts; more trace detail. |
| `--fu-config <path>` | `--mapped` | Restrict function units to one PE variant's op set and latencies (see [Function-unit latencies](#function-unit-latencies-and---fu-config)). |
| `--primitives <preset\|file>` | all | How each element behaves: FIFO full rule, fork, function-unit stall model, op latencies. Default `dfsim` (see [Primitive presets](#primitive-presets)). |
| `--max-cycles N` | both | Give up (exit 2) if the graph hasn't drained after N cycles. Default 10,000,000. |
| `--random-inputs N [--seed S]` | both | Write N random, finite, normal float32 values to every input's `.hex` file before loading. Without `--seed` each run gets fresh data. |
| `--trace <out.csv>` | both | Per-cycle CSV trace of every channel. |
| `--vcd <out.vcd>` | both | VCD waveform of every channel (gtkwave, Surfer, ...). |
| `--stats` | both | Print a statistics summary after the run. |
| `--stats-out <out.csv>` | both | Also write one CSV row of raw counters per node. |
| `--io-config <path>` | both | Intermittent data rates and memory-mapped IO (see [Memory-mapped IO](#memory-mapped-io-and-data-rates)). |
| `--mem-init region=path` | both, repeatable | Pre-load a memory region from a sparse `addr:data` file. |
| `--mem-dump region=path` | both, repeatable | Write a region's final contents after the run (also on a timeout). |
| `--program <path>` | — | Run a host program instead of one graph; needs `--system`. |
| `--system <path>` | `--program` | The memory system (`region`/`cache` lines) shared by every launch. |
| `--program-out <out.csv>` | `--program` | Write each command's ready/start/end cycle. |
| `--verbose` | both | Print a "drained after N cycles" line. |
| `--quiet` | both | Suppress the `expect_count` warning and the `--random-inputs` notice. |
| `--help`, `-h` | — | Print usage. |

For every output, dfsim prints `<name>: file=<path> tokens=<n> cycles=<total>`.

**Exit codes**: `0` drained normally · `1` the graph failed to load or
validate (the message names the offending node) · `2` `--max-cycles` reached,
most likely a deadlock (stuck nodes are listed on stderr, and `--stats` still
reports) · `3` a runtime error such as integer divide-by-zero.

Input and output files are resolved relative to the **current directory**,
so run dfsim from a scratch directory when using `--random-inputs` on
graphs that don't name their files.

## Writing a dataflow graph

Graphs use a small DOT subset: `digraph name { ... }`, node declarations
`name [attrs];`, edges `a -> b [attrs];`, and `//` or `/* */` comments.
Graphviz `graph[...]`/`node[...]`/`edge[...]` default blocks are accepted
and ignored. Every node needs an `opcode`:

| opcode | edges in/out | meaning |
|---|---|---|
| `input` | 0 / 1 | Stream source. Reads one 32-bit value per line from `file=` (default `<name>.hex`): 8 hex digits, no `0x`; blank lines and `#` comments skipped. |
| `output` | 1 / 0 | Stream sink. Writes every value it receives to `file=` (default `<name>.hex`). Optional `expect_count=N` warns if a different number arrives. |
| `buffer` | 1 / 1 | Elastic FIFO, `depth=N` (default 1, i.e. an elastic register). `initial=<8 hex digits>` pre-loads one token — the way to start a feedback loop. `role=reg` makes it the fabric's elastic register: it takes the preset's `reg` behavior and depth. |
| `fork` | 1 / ≥1 | Sends each token to every branch, each with its own handshake. One branch models a fork stage that this mapping doesn't multicast from (e.g. a registered switch-box input). |
| `const` | 0 / 1 | Always-valid constant; `constVal=` is the 32-bit pattern as an unsigned decimal (`1065353216` = 1.0f, `2147483648` = -0.0f). |
| `mem_load` | 0 / 1 | Memory load port; configured through `--io-config`. |
| `mem_store` | 1 / 0 | Memory store port; configured through `--io-config`. |
| *ALU op* | arity / 1 | `opcode=<op>` or `opcode=alu, op=<op>`; see below. |

**ALU ops**, with their default latency in cycles (override per node with
`latency=N`):

| op | arity | latency | semantics |
|---|---|---|---|
| `add`, `sub`, `and`, `or`, `xor` | 2 | 1 | int32 |
| `not` | 1 | 1 | int32 |
| `mul` | 2 | 2 | int32 |
| `div` | 2 | 8 | int32; divide-by-zero stops the run (exit 3) |
| `cmp` | 2 | 1 | unsigned `a < b` as 0/1 |
| `fadd`, `fsub`, `fmul` | 2 | 4 | float32 |
| `fdiv` | 2 | 7 | float32 |
| `fsqrt` (alias `sqrt`) | 1 | 13 | float32 |
| `fexp` | 1 | 5 | float32 |
| `flog` | 1 | 9 | float32 |
| `fsin`, `fcos`, `ftan` | 1 | 12 | float32 (latency is a placeholder) |
| `ffma` | 3 | 4 | float32 `a*b+c`, single rounding |
| `fmsub` (alias `ffms`) | 3 | 4 | float32 `a*b-c`, single rounding |

Operands of a multi-input op are told apart by a `port=a`/`b`/`c` or
`operand=in0`/`in1`/`in2` attribute on each incoming edge. Keys are ranked,
not matched literally, so `{in0, in2}` works for a binary op. Unary ops
need no port attribute.

Fan-in and fan-out are checked strictly at load time, with one convenience:
a non-fork node with several outgoing edges (as SSA-style DFG dumps produce)
gets a fork inserted automatically. Combinational loops — cycles with no
buffer, ALU or other stateful node on them — are rejected with an error.

## Simulating CGRA-ME mapped netlists

A CGRA-ME mapped netlist (`cgrame ... -o mapped.dot`) describes the
hardware after place and route: hierarchical names like
`0:pe_c7_r2.FuncUnit.FuncUnit_FPALU.in_a`, one node per mux, buffer, fork
and pin. dfsim turns each node into a simulator element by its last name
component:

| last component | becomes |
|---|---|
| `io` | input or output, by the original graph's opcode |
| `reg` | elastic register (the preset's `reg` behavior, depth `reg_depth`, default 1) |
| `bufferN…` | buffer, depth from its `depth=` attribute or `--fifo-depth` |
| `fork` | fork, fanout = its out-degree |
| `fpunit_Riken` (RIKEN_Batch), `fpunit` (upstream CGRA-ME) | ALU; op from the original graph, operand order from its `in_a`/`in_b`/`in_c` inputs |
| `const` | constant; value from the original graph's `constVal` |
| anything else | routing wire; one that carries an operation (`maps_to_op`) is a load error, so an unknown cell can't silently drop an op |

Nodes are matched to the original graph through their `maps_to_op` /
`maps_to_val` attributes (CGRA-ME's `_dupN` suffixes are stripped). Routing
wires carry no timing, so by default each chain of them is collapsed into a
direct connection; `--keep-wires` keeps them as zero-latency nodes and
gives identical cycle counts. In `--io-config`, name a mapped netlist's
inputs and outputs by their original graph ids (`a`, not
`0:io_top_1.IOPin.io`); an entry that matches no input or output is
reported on stderr.

```sh
dfsim --graph mapped.dot --mapped --orig-graph kernel.dot --stats
```

**Comparing against the unmapped graph.** Input and output files are named
after the *original* node ids (`<id>.hex`), so a mapped run in the same
directory reuses the inputs of a raw-graph run. Save the raw outputs first,
since the mapped run writes the same file names:

```sh
dfsim --graph kernel.dot --random-inputs 100 --seed 1   # inputs + raw outputs
mkdir raw && cp <output ids>.hex raw/
dfsim --graph mapped.dot --mapped --orig-graph kernel.dot
for f in raw/*.hex; do cmp $f $(basename $f); done      # must match bit for bit
```

Don't pass `--random-inputs` to both runs of a multi-input kernel and
expect identical data — see [Known limitations](#known-limitations).

**Buffer depths.** CGRA-ME output carries no buffer depths, so `--fifo-depth`
applies one depth everywhere. To size buffer *roles* differently — e.g. a
PE's operand buffers (`buffA`/`buffB`/`buffC`) versus its output buffer
(`buffOut`) — write a copy of the netlist with explicit depths:

```sh
python3 scripts/override_buffer_depth.py mapped.dot mapped_d.dot \
    --set buffA=2 --set buffB=2 --set buffC=2 --set buffOut=8
```

### Function-unit latencies and `--fu-config`

The float32 latencies above are those of the elastic_RIKEN fabric's
`fpunit_Riken` function unit: its add, subtract, multiply, FMA and FMS all
share one multiply-then-add datapath (4 cycles), while exp, log, divide and
square root have their own units. A mapped netlist carries no latencies of
its own, so dfsim uses this table unless `--fu-config` overrides it.

`--fu-config <file>` describes one PE variant: one `<op> <latency>` pair
per line (`#` comments allowed). Only the listed ops are allowed — a
netlist using any other op is rejected at load time — and their latencies
replace the defaults. `configs/fu_cgra_full_8x32.txt` (10 ops, identical
to the defaults) and `configs/fu_cgra_8x32.txt` (a 5-op variant without
exp/log/div/sqrt/cmp) are ready-made examples. List every spelling your
netlists use: `sqrt` and `fsqrt` are separate entries.

In the raw DOT dialect, set `latency=N` on the node instead.

### Mapping tips for CGRA-ME

- **ClusteredMapper and output operand tags.** If your DFG tags edges into
  output nodes (`"n16" -> "n17" [operand=in0]`), ClusteredMapper can never
  route them and fails after its full iteration budget, even for tiny
  kernels. `scripts/strip_output_operand_tags.py in.dot out.dot` removes
  those tags (node ids are unchanged, so the original graph still works as
  `--orig-graph`).
- **Pinning IO to array edges.** `scripts/gen_fixed_ports.py kernel.dot
  rw_sides ports.txt` writes a `cgrame --fixed-ports` file that puts all
  inputs on the top/left edges and all outputs on the bottom/right
  (`mixed` interleaves them on every edge instead). cgrame only honors
  `--fixed-ports` together with `--gen-visual` or `--gen-testbench`.

## Primitive presets

Elastic CGRA RTLs build the same elements — FIFOs, registers, forks,
function units — with different handshake details, and those details
change throughput. dfsim keeps a node's *role* (decided by the loader from
the graph) separate from its *behavior* (decided by `--primitives`), so the
same netlist can be simulated as several fabrics. Behavior is never
inferred from node names.

| Role | Implementations |
|---|---|
| `buffer` | `accept_on_dequeue` (a full FIFO accepts while it dequeues), `stop_when_full` (ready = not full; a depth-1 buffer runs at half rate), `follow_downstream` (ready = downstream ready) |
| `reg` | the same three, plus `reg_depth` (slots, default 1) |
| `fork` | `combinational` (0-cycle eager fork), `registered` (a 1-slot register in front of it, refilled the cycle it empties) |
| `fu` | `per_stage` (elastic stages; bubbles collapse under a stall), `stall_all` (the whole pipeline stalls when downstream does), `stall_all_bubble` (also advances while its last stage is empty) |
| `lat` | per-op latency table; a node's `latency=` and `--fu-config` still win |

| Preset | buffer | reg | fork | fu | latencies |
|---|---|---|---|---|---|
| `dfsim` (default) | accept_on_dequeue | accept_on_dequeue | combinational | per_stage | the ALU table above |
| `cgrame-riken-batch` | stop_when_full | stop_when_full, 2 slots | combinational | stall_all | the ALU table above |
| `cgrame-vanilla` | stop_when_full | follow_downstream | combinational | stall_all | fadd/fsub 3, fmul 6, fsqrt 10, fdiv 15 |
| `chigra` | stop_when_full | accept_on_dequeue | registered | stall_all_bubble | the ALU table above |

`cgrame-riken-batch`, `cgrame-vanilla` and `chigra` each match their
fabric's RTL primitives cycle for cycle; the CGRA-ME traces are in
`calibration/` and checked by `make test`, including a whole mapped 8x16
upstream CGRA-ME fabric (3200 IO transfers). `dfsim` stays the default so
existing results reproduce. On lane-replicated 8x16 kernels at ideal
memory speed, `cgrame-riken-batch` runs about 5% slower than `dfsim`,
mostly because a full FIFO cannot accept on the cycle it is emptied.

A preset file starts from a built-in preset and overrides roles:

```
base      cgrame-riken-batch   # optional, first line; default dfsim
buffer    accept_on_dequeue
reg_depth 1
lat       fadd 5
```

In the raw DOT dialect a single node can override its role with `impl=`
(e.g. `b1 [opcode=buffer, depth=1, impl=stop_when_full]`). `--stats` prints
the resolved preset on its first line.

## Memory-mapped IO and data rates

`--io-config <file>` adds two things to any IO node, in either dialect:
an intermittent data rate, and memory-mapped load/store behavior. One
directive per line, keyed by node name (in the mapped dialect: the
*original* graph's node id):

```
<node> rate=elastic | rate=random p=<0..1> [seed=<n>] | rate=duty active=<n> period=<n>
<node> mem=load|store [dimx= incx= ldx= startx=] [dimy= ...] [dimz= ...]
                      base=<addr> [region=<name>] [max_outstanding=<n>] [latency=<n>]
                      [cache=<name>] [accumulate=f32]
region <name> timing=fixed
region <name> timing=ramulator config=<exported.yaml> clock_ns=<CGRA clock period in ns>
       [line_bytes=<4..256> [line_buffer=] [line_misses=] [prefetch=] [write_lines=] [write_idle=]]
region <name> timing=spm [banks=<n, default 16>] [latency=<cycles, default 1>]
cache <name> region=<name> [line_bytes=... as above] [link_latency=<n>] [link_rate=<n>] [link_queue=<n>]
```

### Data rates

`rate=random` makes a source or sink active each cycle with probability
`p` (seeded per node from `seed=`, or from the global `--seed`);
`rate=duty` is active for `active` of every `period` cycles. Either way the
computed values are unchanged — only timing moves — which makes them handy
for stress-testing backpressure.

### Load/store ports

A `mem_load` node streams memory contents; a `mem_store` node writes its
input stream to memory. Each has a three-level address generator (X
innermost) modeled on a CGRA load/store tile:

```
addr = (IterX*LdX + IterY*LdY + IterZ*LdZ) * 4 + base
```

`dim` is an dimension's trip count, `inc` its index step, `ld` its address
multiplier (leading dimension), `start` its first index; omitted dimension contribute nothing.
A port issues `dimx*dimy*dimz` accesses. Loads allow `max_outstanding`
requests in flight (default 8) and take `latency` cycles each on a fixed
region (default 2). Stores are posted.

In a mapped netlist **any IO pin can be a load/store port**: give the
original input/output node a `mem=load`/`mem=store` line, no change to the
netlist needed.

**Regions** are independent memories. Ports without `region=` share
`"default"`, so a store and a load see each other's data. Initialize and
inspect them with `--mem-init` and `--mem-dump`, using a sparse
`<addr hex>:<data hex>` format:

```
00001000:3F800000
00001004:40000000
```

`examples/memory/` is a complete load → multiply → store example:

```sh
cd examples/memory
../../dfsim --graph graph.dot --io-config io_config.txt \
    --mem-init default=mem_init.txt --mem-dump default=mem_out.txt
```

### Real DRAM timing

With a Ramulator2 build, `region <name> timing=ramulator config=<yaml>
clock_ns=<ns>` backs a region with a cycle-level DRAM model, so load
latency reflects row hits, conflicts, refresh and contention. `clock_ns`
is the CGRA's clock period; dfsim ticks the DRAM at its own clock and
converts exactly between the two. Every region is an independent channel,
so grouping ports into regions models how load/store tiles share memory
channels.

Ready-made configs (FRFCFS scheduler, open-row policy, one channel):

| config | memory |
|---|---|
| `configs/ramulator_ddr4.yaml` | DDR4-2400 |
| `configs/ramulator_ddr5.yaml` | DDR5-4800 |
| `configs/ramulator_lpddr5.yaml` | LPDDR5-6400 |
| `configs/ramulator_gddr6.yaml` | GDDR6-14000 |
| `configs/ramulator_hbm2.yaml` | HBM2-2000 |
| `configs/ramulator_hbm3.yaml` | HBM3-6400 |

Variants: `ramulator_<std>_mop4clxor.yaml` use Ramulator2's MOP4CLXOR
address mapping (consecutive lines spread over bank groups, XOR bank
hashing) instead of RoBaRaCoCh, and `ramulator_ddr4_ch{2,4,8,16}.yaml`,
`ramulator_gddr6_mop4clxor_ch{2,4,8,16}.yaml` and
`ramulator_hbm3_mop4clxor_ch{2,4,8,16}.yaml` interleave lines over several
channels of one region. `scripts/cgraexp` can also derive an N-channel
config from any single-channel one.

Each `.yaml` is exported from the `.py` beside it; edit the `.py` and run
`make ramulator-configs` to regenerate them (needs `make ramulator` first).
On a Ramulator2 region `latency=` is not allowed — the DRAM decides — but
`max_outstanding=` still applies. `--stats` reports `backend_stall` when a
port is blocked by a full DRAM queue.

### Line coalescing and caches

By default every 4-byte access is its own DRAM transaction. `line_bytes=`
on a `timing=ramulator` region puts a coalescer in front of it
(`src/line_timing_model.h`), shared by the region's ports:

- one DRAM request per line; reads to a line already in flight are merged;
- recently completed lines are kept in an LRU buffer (`line_buffer=`,
  default 8 lines) and serve reads one cycle later;
- at most `line_misses=` lines are in flight (default 32);
- `prefetch=` also requests that many following lines on a miss or first
  touch of a line (default 0);
- writes are combined per line in `write_lines=` open lines (default 8); a
  line is written back when full, evicted, or idle for `write_idle=`
  cycles (default 64).

Set `line_bytes=` to the standard's transaction size: 64 for DDR4/DDR5, 32
for LPDDR5, GDDR6, HBM2 and HBM3. The coalescer models timing only; stored
data reaches the region immediately.

A **cache** (`cache <name> region=<r> ...`, selected with `cache=<name>` on
a `mem=` line) is a coalescer of its own, with the same keys, for just the
ports that name it. A port with `cache=` may omit `region=`. Several
caches of one region share its DRAM through a round-robin arbiter
(`src/link_arbiter.h`). Each cache reaches the arbiter over a link with:

- `link_latency=`: one-way latency in cycles (default 1, minimum 1); read
  data returns with the same latency;
- `link_rate=`: requests forwarded per cycle (default 1, 0 = unlimited);
- `link_queue=`: queue depth (default 16); a full queue refuses requests.

Ports of the region without `cache=` use the region's own coalescer, if
any, with a 1-cycle link. Caches of one region share all of its
(interleaved) channels; a cache alone in its region has private channels.
The link is a fixed-latency stand-in for a real interconnect.

`--stats` prints one `Memory region` line per region with its DRAM
traffic, and one `Memory cache <name> (region <r>)` line per cache: reads,
line reads, merges, buffer hits, prefetches, line writes, and the link's
traffic, refusals and queueing delay.

### Scratchpads and accumulating stores

`region <name> timing=spm banks=<n> latency=<n>` is an on-chip scratchpad
(`src/spm_timing_model.h`). Words are interleaved over single-ported banks
(bank = word address mod `banks`); each bank serves one read or write per
cycle and refuses a second. Reads complete after `latency` cycles; writes
are posted. All ports and DMA engines using the region compete for its
banks.

`accumulate=f32` on a `mem=store` line adds each stored value to the word
already in memory (IEEE float32). Into a scratchpad this is one bank access,
like an accumulator SRAM. Through a coalescer in front of DRAM the line is
also read, so a line of accumulates costs one line read plus one line write.

### Host programs: DMA and kernel launches

`dfsim --program prog.txt --system system.txt` runs a host program
(`src/program.h`) of DMA transfers and kernel launches against one memory
system that persists across launches. `system.txt` holds the `region` and
`cache` lines; each launch's io file then holds only `mem=` lines.

```
dma_engine <name> [chunk=<bytes, default 64>] [lines=<chunks in flight, default 16>] [rate=<chunks/cycle>]
dma <id> engine=<name> src=<region>:<addr> dst=<region>:<addr> bytes=<row bytes>
         [rows=<n>] [src_pitch=<bytes>] [dst_pitch=<bytes>] [after=<id>,...]
run <id> graph=<dot> [orig=<raw dfg>] io=<io config> [setup=<cycles>] [after=<id>,...]
```

- **Kernels** run one at a time, in program order (`orig=` loads `graph` as
  a mapped netlist). A run's `setup=` cycles (reconfiguration) start as
  soon as the previous kernel drains, so they overlap waiting for data. The
  kernel itself starts once setup is done and every command in `after=`
  has completed.
- **DMA engines** each process their transfers in order; different engines
  run in parallel. A transfer copies `rows` rows of `bytes` bytes (2D
  strided with the pitches), cut into `chunk`-byte pieces. Costs depend
  on the region: one request per chunk to a Ramulator2 region (bypassing
  its caches), one per word to a scratchpad, nothing to a fixed region.
- `after=` may only name earlier commands.

`--mem-init`/`--mem-dump` and `--stats` apply to the system's regions, and
`--program-out` writes one CSV row per command (`id,kind,ready,start,end,bytes`).
`tests/26_program/` is a small complete example: DMA into a scratchpad, two
accumulating launches, DMA back out.

### Energy and EDP

Energy is computed after a run from the counters it prints; it never
changes timing. In a `WITH_RAMULATOR=1` build, every Ramulator2 controller
gets a `DfsimPower` plugin (`src/ramulator_power_plugin.cpp`; Ramulator2
itself is unmodified). It counts activations, precharged banks, read and
write bursts, refreshes, and each rank's (HBM: pseudo channel's) active and
idle cycles. `--stats` appends these to the region's line as
`dram power (<std>): ... act= pre= rd= wr= ref.<cmd>= active= idle=`.

`scripts/cgraexp/energy.py` turns a run's statistics into an energy
breakdown (pJ) and an energy-delay product (pJ × ns):

```python
from cgraexp.energy import EnergyModel
model = EnergyModel(cacti='/path/to/cacti')   # a CACTI 7 binary
e = model.run_energy('work/<run>')            # a Runner/ProgramRunner run directory
print(e['dram_pj'], e['sram_pj'], e['edp_pj_ns'])
```

- **DDR4**: DRAMPower's equations on per-device datasheet currents (Micron
  4Gb DDR4-2400 x8), times the devices per rank. I/O and termination
  energy is a parameter (`dram_io_pj_bit`), not counted by default.
- **HBM2/HBM3**: energy per activation and per bit from O'Connor et al.,
  *Fine-Grained DRAM* (MICRO 2017), HBM2 figures. No background or refresh
  energy.
- **On-chip SRAM**: [CACTI 7](https://github.com/HewlettPackard/cacti) at
  22 nm by default. A coalescer's line buffer, miss table and
  write-combining entries are modeled as fully associative arrays, and a
  scratchpad as banked RAM (its capacity given per run). `device=` selects
  CACTI's transistor types: `'mixed'` (default), `'hp'` or `'lstp'`. CACTI
  runs once per geometry and the result is cached.
- Link (`link_pj_bit`) and PE (`pe_op_pj`) energy are parameters, not
  counted by default.

## Tracing and statistics

**Traces.** `--trace out.csv` writes
`cycle,node,direction,port,valid,ready,data` for every channel every cycle,
seen from both the producer (`out`) and each consumer (`in`, labeled
`in_a`/`in_b`/... on ALUs). `--vcd out.vcd` writes the same signals as a
waveform, scoped per node, with a `clk` and a `cycle` counter.

**Statistics.** `--stats` prints:

- node counts (ALUs broken down by op);
- cycles to drain;
- pipeline latency to the first token on each output;
- functional-unit utilization per op;
- buffer occupancy grouped by depth (average, peak, % empty/full);
- fork branch synchronization — how often forks wait on a slow branch;
- pipelining efficiency against a throughput-only ideal;
- the most likely bottleneck node;
- reconvergent-path imbalance (below).

`--stats-out out.csv` adds one row per node with every raw counter. Both
work on timed-out runs too, which is usually when you need them.

### Reconvergent-path imbalance

A multi-input ALU (a *join*) fires only when all operands arrive, so if
one operand's path is structurally longer, the join keeps waiting on it.
dfsim reports two views per join:

- **Observed**: `straggler_a`/`_b`/`_c` count, for each port, the cycles
  that port was the one still missing.
- **Static lower bound**: walking each operand back to the fork where the
  paths split (1 cycle per buffer/register, an ALU's latency per ALU), the
  per-branch cost and the imbalance `max - min` between branches.

The static number assumes no contention; the gap between it and the
observed behavior shows what contention costs. It's also a starting point
for how much buffering the fast branch needs (`--fifo-depth`,
`override_buffer_depth.py`). Joins whose paths pass through another join,
a loop, or no fork at all are reported with the reason instead of a
number.

## Tools

Standalone helpers in `scripts/` (Python 3; Graphviz for rendering):

| script | purpose |
|---|---|
| `stats_heatmap.py` | Color a graph or a CGRA PE grid by any `--stats-out` metric (`--list-metrics`), one PE role at a time (`--role alu`, `--role buffA`, ...). |
| `mapping_visualizer.py` | Draw a mapping's PE grid: each PE's operator, every routed value colored by datapath, unrolled copies by `cgra_iteration`. |
| `override_buffer_depth.py` | Copy a mapped netlist with per-role buffer depths. |
| `strip_output_operand_tags.py` | Prepare a DFG for CGRA-ME's ClusteredMapper (see [Mapping tips](#mapping-tips-for-cgra-me)). |
| `gen_fixed_ports.py` | Write a cgrame `--fixed-ports` file pinning IO to array edges by policy. |
| `mem_sweep.py` | Simulate a mapped kernel with every IO pin as a load/store tile, across memory models and port-to-channel groupings, checking every run bit-exactly against a raw-graph reference run. |
| `cgraexp/` | Python harness for memory-system sweeps over mapped kernels: describe runs (workload, memory, region grouping, data layout, coalescer or cache budget, link), run them cached and checked bit-exactly, get one CSV row per run. `cgraexp.program` builds and runs host programs; `cgraexp.energy` adds energy and EDP. See the module docstrings. |
| `kernel_collection.mk` | Batch Makefile: simulate every `<kernel>/kernel_dfg.dot` in a folder, optionally map each with cgrame and simulate the result (`make -f <dfsim>/scripts/kernel_collection.mk mapped`). |

```sh
# Heatmap of ALU utilization over a mapped array
python3 scripts/stats_heatmap.py --graph mapped.dot --stats stats.csv \
    --metric alu-utilization-pct --role alu -o alu

# Operator/datapath picture of a mapping
python3 scripts/mapping_visualizer.py --graph mapped.dot --orig-graph kernel.dot -o mapping
```

## Example workflow

`benchmarks/` holds seven kernels — blackscholes, fft, gelu (plain and
unrolled), gemv, nbody and stencil — each as a DFG and a CGRA-ME mapping on
an 8×16 elastic_RIKEN array (`rows=8 cols=16 fu_type=full`). They ship
without input data. Using `stencil`, from a scratch directory, with
`$DFSIM` pointing at this repository:

**1. Simulate the DFG**, generating 20 random values per input:

```sh
$DFSIM/dfsim --graph $DFSIM/benchmarks/stencil_dfg.dot --random-inputs 20 --seed 1 --stats
mkdir raw && cp store_*.hex raw/
```

176 nodes (32 inputs, 16 outputs, 80 float ops, 32 constants, 16 forks),
**265 cycles**.

**2. Simulate the mapped netlist on the same inputs:**

```sh
$DFSIM/dfsim --graph $DFSIM/benchmarks/stencil_mapped.dot --mapped \
    --orig-graph $DFSIM/benchmarks/stencil_dfg.dot --stats
for f in raw/*.hex; do cmp $f $(basename $f); done
```

1,226 hardware nodes (613 buffers, 453 forks) behind the same 80
operations, **214 cycles**, and every output identical to step 1.

**3. Ask a what-if** — a multiplier twice as slow — and see where it hurts:

```sh
printf 'fadd 4\nffma 4\nfmul 8\n' > fu_slow_fmul.txt
$DFSIM/dfsim --graph $DFSIM/benchmarks/stencil_mapped.dot --mapped \
    --orig-graph $DFSIM/benchmarks/stencil_dfg.dot \
    --fu-config fu_slow_fmul.txt --stats-out stats.csv --quiet
python3 $DFSIM/scripts/stats_heatmap.py --graph $DFSIM/benchmarks/stencil_mapped.dot \
    --stats stats.csv --metric alu-utilization-pct --role alu -o stencil_alu
```

214 → **242 cycles**, and `stencil_alu.png` shows which PEs are saturated.

## How it works

### The elastic handshake

Every edge is a **channel**: 32 bits of data, `valid` from the producer and
`ready` from the consumer. A token moves on a cycle when `valid && ready`.
Every stateful element is built from one primitive, an N-slot elastic FIFO
(`src/elastic_fifo.h`; depth 1 is an elastic register):

```
valid_out = !empty
ready_in  = count < depth || (count == depth && ready_out)
```

so a full FIFO still accepts a token on the cycle it passes one on, and
throughput stays at one token per cycle. Sources, buffers and every ALU
pipeline stage are such FIFOs. An ALU is a chain of `latency` depth-1
stages behind a **join**: it fires only when every operand is valid and
stage 0 has room. A **fork** keeps a per-branch "already sent" bit so that
a branch waiting on a slow sibling never sees the same token twice.
Constants are always valid and hold no state.

### Three strictly-ordered phases per cycle

1. **Phase A — valid, forward.** Every node computes its output `valid`
   from its own committed state.
2. **Phase B — ready, backward, to a fixed point.** All `ready` signals start
   high and nodes recompute them until nothing changes; values only ever
   fall, so this always settles.
3. **Phase C — commit.** Every node updates its state from the settled
   valid/ready snapshot, independently of the others.

Trace and statistics observers run between B and C, so they see each
cycle's final signals.

### Validation and termination

Graphs are validated completely at load time — edge counts, attributes,
known ops, no combinational loops — so a loaded graph always simulates.
A run ends when every source is exhausted and no buffer, ALU stage or
source still holds a token (a buffer fed only by constants always holds
a copy of one, which doesn't count); the drain cycle count is exact. If that hasn't
happened by `--max-cycles`, dfsim lists the nodes still holding tokens and
exits with code 2.

The original design spec is in `docs/design-spec.md`; the source cites its
sections (`§2.3`, ...) where it implements them.

## Testing

`make test` runs `tests/run_tests.sh`: unit tests for the FIFO, address
generator and memory ports, plus scenario tests covering pipelines,
latency, throughput, backpressure, feedback loops, load-time rejections,
deadlocks, FMA, real DFGs checked against an independent Python reference
interpreter, mapped netlists (with and without `--keep-wires`), memory
ports in both dialects, intermittent rates, traces and statistics. It also
checks the primitive presets, including the CGRA-ME RTL traces in
`calibration/`. Every
check is an exit code, a byte-exact output comparison, or an assertion on
reported counters. It also covers the coalescer, the link arbiter, the
scratchpad and program mode. `make WITH_RAMULATOR=1 test-ramulator` adds
the Ramulator2 tests, including caches sharing a region and the power
counters.

## Known limitations

- `--random-inputs` with the same `--seed` produces different per-input
  data for a raw graph and its mapped netlist when there are several
  inputs (one random stream is drawn across the inputs in each loader's own
  order). To compare the two, generate inputs once and reuse the files, as
  shown above.
- `fsin`/`fcos`/`ftan` and the integer ops have placeholder latencies as the 
  real elastic_RIKEN architecture does not have such operators.
- A load/store port performs one static address sweep per run; ports that
  would be re-triggered per block need one node per block.
- Out-of-order DRAM completions are always returned to a port in issue
  order. Same-cycle access to one address by a load and a store resolves in
  node declaration order.
- The cache-to-DRAM link is a fixed latency and rate, not a network model.
  Coalescers and DMA model timing only; data moves functionally.
- Energy: no DDR4 I/O, link or PE energy by default; HBM figures are HBM2's
  and have no background or refresh energy; the DDR4 currents are for a 4Gb
  device.

## Contributing

Issues and pull requests are welcome. `AGENTS.md` describes the code
conventions and the invariants that keep the simulator exact — read it
before changing simulation code, and run `make test` after any change.

## License

dfsim is released under the [MIT License](LICENSE).

Ramulator2, in `thirdparty/ramulator2`, is a separate project under its own
MIT License (SAFARI Research Group, ETH Zürich and Carnegie Mellon
University). The mapped netlists in `benchmarks/` and `tests/` were
produced with CGRA-ME.
