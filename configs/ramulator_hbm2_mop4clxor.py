"""Same system as configs/ramulator_hbm2.py, but with Ramulator2's MOP4CLXOR
address mapper (consecutive lines spread over bank groups, XOR bank
hashing) instead of RoBaRaCoCh, for address-mapping
comparisons.

Ramulator2 config for dfsim's --io-config `region ... timing=ramulator`
directive: a single-channel HBM2-2000 (8Gb), one pseudo-channel pair system, FRFCFS-scheduled, open-row
policy. Same structure as ramulator_ddr4.py (see its docstring for how the
External frontend and dfsim's clock_ns interact); only the DRAM standard,
its presets, and the standard-specific controller/refresh differ, so the
memory-model comparison varies one thing. Exported to ramulator_hbm2.yaml
via `make ramulator-configs`.
"""

import ramulator

frontend = ramulator.frontend.External(clock_ratio=1)

dram = ramulator.dram.HBM2(
    org_preset="HBM2_8Gb",
    timing_preset="HBM2_2000Mbps",
)

ctrl = ramulator.controller.HBM12(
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
