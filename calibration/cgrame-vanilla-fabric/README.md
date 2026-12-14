# Vanilla CGRA-ME whole-fabric check

`../cgrame-vanilla/` checks upstream CGRA-ME's `elastic_RIKEN` primitives one
at a time. This directory checks a whole mapped fabric: `mapped.dot`, loaded
by dfsim's mapped loader under `--primitives cgrame-vanilla`, against the
8x16 `cgra_U0` that CGRA-ME generates, configured with that mapping's
bitstream.

- CGRA-ME: upstream `284ce2207`, `elastic_RIKEN` with `rows=8 cols=16` and
  the default FU (fadd, fmul, fdiv, sqrt).
- Mapping: `dfg.dot`, i.e. y = (a / b) * 0.5 and z = (a / b) + b, mapped by
  `cgrame -c elastic_RIKEN --arch-opts "rows=8 cols=16" -g dfg.dot -o
  mapped.dot`. It exercises operand order (fdiv `LHS`/`RHS`), the 15-cycle
  fdiv, a constant, two multicast values (`a / b` and `b`) through crossbar
  forks, buffers and IO registers.
- RTL side (recorded into `golden_rtl.txt`): the configurator's exact bit
  sequence shifted into `ConfigIn`, then 200 tokens per input (`a.hex`,
  `b.hex`) under the four per-port duty-gate scenarios of `scenarios.h`
  (dfsim's `rate=duty`): free streaming, slow inputs, stalled outputs, and
  both. CGRA-ME does not ship the FloPoCo cores its Verilog instantiates;
  they compute data only (an FP unit's valid/stop timing is the CGRA-ME
  wrapper's own valid shift register), so they were stubbed and output
  data is not compared (`-`).
- dfsim side: `dfsim_side.py` prints the same transfers from dfsim's
  `--trace`. A mapped netlist keys `--io-config` by original DFG id, so the
  duty gates go to `a,b,y,z`.

Result: all 3200 transfers are identical in cycle, including the throughput
collapse when streaming freely: with one stall domain per FU and the
15-cycle fdiv, the fabric accepts 5 tokens per 23 cycles. Under `dfsim`,
`cgrame-riken-batch` or `chigra`, 2527-2539 of the 3200 lines differ
(`make check PRESET=...`).

Cycle numbers start at 1, like dfsim's: dfsim's cycle 0 is the input
source's register loading the first token, offered from cycle 1.
