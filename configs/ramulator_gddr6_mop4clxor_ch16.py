"""16 channels of configs/ramulator_gddr6_mop4clxor.py, one controller each, lines
interleaved across channels (CacheLineInterleave), for channel-scaling
studies.

Same system as configs/ramulator_gddr6.py, but with Ramulator2's MOP4CLXOR
address mapper (consecutive lines spread over bank groups, XOR bank
hashing) instead of RoBaRaCoCh, for address-mapping
comparisons.

Ramulator2 config for dfsim's --io-config `region ... timing=ramulator`
directive: a single-channel GDDR6-14000 (8Gb x16; 8Gb is the only density Ramulator2 has refresh timings for) system, FRFCFS-scheduled, open-row
policy. Same structure as ramulator_ddr4.py (see its docstring for how the
External frontend and dfsim's clock_ns interact); only the DRAM standard,
its presets, and the standard-specific controller/refresh differ, so the
memory-model comparison varies one thing. Exported to ramulator_gddr6.yaml
via `make ramulator-configs`.
"""

import ramulator

frontend = ramulator.frontend.External(clock_ratio=1)

dram = ramulator.dram.GDDR6(
    org_preset="GDDR6_8Gb_x16",
    timing_preset="GDDR6_14000_1350mV_double",
)

ctrl = ramulator.controller.GenericDDR(
    dram=dram,
    scheduler=ramulator.scheduler.FRFCFS(),
    refresh_manager=ramulator.refresh_manager.AllBank(),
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
