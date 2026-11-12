"""Same system as configs/ramulator_lpddr5.py, but with Ramulator2's MOP4CLXOR
address mapper (consecutive lines spread over bank groups, XOR bank
hashing) instead of RoBaRaCoCh, for address-mapping
comparisons.

Ramulator2 config for dfsim's --io-config `region ... timing=ramulator`
directive: a single-channel LPDDR5-6400 (16Gb x16) system, FRFCFS-scheduled, open-row
policy. Same structure as ramulator_ddr4.py (see its docstring for how the
External frontend and dfsim's clock_ns interact); only the DRAM standard,
its presets, and the standard-specific controller/refresh differ, so the
memory-model comparison varies one thing. Exported to ramulator_lpddr5.yaml
via `make ramulator-configs`.
"""

import ramulator

frontend = ramulator.frontend.External(clock_ratio=1)

dram = ramulator.dram.LPDDR5(
    org_preset="LPDDR5_16Gb_x16",
    timing_preset="LPDDR5_6400",
    rank=1,
)

ctrl = ramulator.controller.LPDDR5(
    dram=dram,
    scheduler=ramulator.scheduler.FRFCFS(),
    refresh_manager=ramulator.refresh_manager.AllBank(),
    row_policy=ramulator.row_policy.Open(),
    addr_mapper=ramulator.addr_mapper.MOP4CLXOR(),
)

mem = ramulator.memory_system.GenericDRAM(
    clock_ratio=3,
    controllers=[ctrl],
    channel_mapper=ramulator.channel_mapper.CacheLineInterleave(),
)

sim = ramulator.Simulation(frontend, mem)
sim.run()
