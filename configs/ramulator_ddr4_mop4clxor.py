"""Same system as configs/ramulator_ddr4.py, but with Ramulator2's MOP4CLXOR
address mapper (consecutive lines spread over bank groups, XOR bank
hashing) instead of RoBaRaCoCh, for address-mapping
comparisons.

Ramulator2 config for dfsim's --io-config `region ... timing=ramulator`
directive (see src/io_config.h, src/ramulator_timing_model.h). Exported to
configs/ramulator_ddr4_mop4clxor.yaml via `make ramulator-configs`
(PYTHONPATH=thirdparty/ramulator2/python python3 -m
ramulator export configs/ramulator_ddr4.py -o configs/ramulator_ddr4_mop4clxor.yaml)
-- the checked-in .yaml is what dfsim itself actually loads at runtime
(Ramulator::Config::parse_config_file only accepts this machine-generated
form, never a script directly).

An External frontend (clock_ratio=1 -- dfsim's own RamulatorTimingModel
drives mem->tick() directly via its own clock_ns/tCK accumulator, so no
extra ratio is needed here) feeding a single-channel DDR4-2400 DRAM
system, FRFCFS-scheduled, open-row policy -- a standard, unexotic
baseline chosen to demonstrate real row-hit-vs-row-conflict latency
variability (roughly 6 CGRA cycles for a row hit vs. ~43 for a row
conflict at clock_ns=1.0), not to model any particular real platform.
"""

import ramulator

frontend = ramulator.frontend.External(clock_ratio=1)

ddr4 = ramulator.dram.DDR4(
    org_preset="DDR4_8Gb_x8",
    timing_preset="DDR4_2400R",
    rank=1,
)

ctrl = ramulator.controller.GenericDDR(
    dram=ddr4,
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

stats = sim.stats
if stats:
    ctrl_stats = stats["memory_system"]["controller"]
    print(f"Controller cycles:     {ctrl_stats['cycles']}")
    print(f"Avg read latency:      {ctrl_stats['avg_read_latency']:.1f} cycles")
    print(f"Read requests:         {ctrl_stats['num_read_reqs']}")
    print(f"Write requests:        {ctrl_stats['num_write_reqs']}")
    print(f"Row hits:              {ctrl_stats['row_hits']}")
    print(f"Row misses:            {ctrl_stats['row_misses']}")
    print(f"Row conflicts:         {ctrl_stats['row_conflicts']}")
