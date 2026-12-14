# Primitive calibration against RTL

Each directory checks one fabric's dfsim primitive set against traces
recorded from that fabric's own RTL, cycle for cycle. The single-primitive
checks share the stimulus in `scenarios.h`: scripted token arrivals and
downstream stops, plus three random 260-cycle runs. For each module an RTL
driver (Verilator) and a dfsim driver print the cycle (and data) of every
transfer, and the two must be identical. The RTL output is checked in as
`golden_rtl.txt`, so `make check` (run by `make test`) needs no RTL tools.
The RTL harnesses that recorded the traces are not part of this repository.

| Directory | RTL | dfsim primitive set | Traces |
|---|---|---|---|
| `cgrame-vanilla/` | upstream CGRA-ME `elastic_RIKEN` (`284ce2207`) | `--primitives cgrame-vanilla` | 56 |
| `cgrame-riken-batch/` | CGRA-ME RIKEN_Batch | `--primitives cgrame-riken-batch` | 72 |
| `cgrame-vanilla-fabric/` | a whole mapped 8x16 upstream CGRA-ME `cgra_U0` (`284ce2207`) | `--mapped` + `--primitives cgrame-vanilla` | 3200 transfers |

What each fabric's primitives turned out to be (`chigra` is the Chi-GRA
elastic CGRA's set, calibrated the same way against its Chisel RTL):

| Role | dfsim default | RIKEN_Batch | vanilla CGRA-ME | Chi-GRA |
|---|---|---|---|---|
| buffer | accept_on_dequeue | stop_when_full (fwft_fifo) | stop_when_full (fwft_fifo) | stop_when_full (Queue, skid) |
| reg | accept_on_dequeue, 1 slot | stop_when_full, 2 slots (data + skid register) | follow_downstream, 1 slot | accept_on_dequeue, 1 slot |
| fork | combinational | combinational | combinational | registered (refill) |
| fu | per_stage | stall_all | stall_all | stall_all_bubble |
| latency | alu_ops.cpp | alu_ops.cpp | fadd 3, fmul 6, sqrt 10, fdiv 15 | alu_ops.cpp |

Scope: the first two check single primitives in isolation;
`cgrame-vanilla-fabric/` checks a whole mapped fabric end to end. Operand
joins, constants and the arrangement of primitives inside a PE are graph
structure (the loaders' job) and are not covered by the single-primitive
checks. The data path of the CGRA-ME FP cores is not simulated (their
wrappers carry valid/stop only; the FloPoCo cores are not in the CGRA-ME
repository), so their traces have no data column. The CGRA-ME harnesses
idle 4 cycles after reset before the first token: the FU wrapper adopts its
configured opcode on the first edge after reset.
