"""16 channels of configs/ramulator_hbm3_mop4clxor.py, one controller each, lines
interleaved across channels (CacheLineInterleave), for channel-scaling
studies.

Same system as configs/ramulator_hbm3.py, but with Ramulator2's MOP4CLXOR
address mapper (consecutive lines spread over bank groups, XOR bank
hashing) instead of RoBaRaCoCh, for address-mapping
comparisons.

Ramulator2 config for dfsim's --io-config `region ... timing=ramulator`
directive: a single-channel HBM3-6400 (16Gb 8-high) system, FRFCFS-scheduled, open-row
policy. Same structure as ramulator_ddr4.py (see its docstring for how the
External frontend and dfsim's clock_ns interact); only the DRAM standard,
its presets, and the standard-specific controller/refresh differ, so the
memory-model comparison varies one thing. Exported to ramulator_hbm3.yaml
via `make ramulator-configs`.
"""

import ramulator

frontend = ramulator.frontend.External(clock_ratio=1)

dram = ramulator.dram.HBM3(
    org_preset="HBM3_16Gb_8hi",
    timing_preset="HBM3_6400Mbps",
)

ctrl = ramulator.controller.HBM34(
    dram=dram,
    scheduler=ramulator.scheduler.FRFCFS(),
    refresh_manager=ramulator.refresh_manager.HBM34PerBankRefresh(),
    row_policy=ramulator.row_policy.Open(),
    addr_mapper=ramulator.addr_mapper.MOP4CLXOR(),
)

mem = ramulator.memory_system.GenericDRAM(
    clock_ratio=3,
    controllers=[ctrl] * 16,
    channel_mapper=ramulator.channel_mapper.CacheLineInterleave(),
)

sim = ramulator.Simulation(frontend, mem)
sim.run()
