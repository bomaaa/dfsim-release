"""Python harness for dfsim memory-system experiments on mapped kernels.

An experiment is plain Python: describe each run as a `Run` (workload,
memory, grouping, layout, coalescer, ...), hand the list to a `Runner`, and
get one flat row per run back (every parameter and every metric a column).

    from cgraexp import *
    w = Workload.from_dir('path/to/workloads/gelu')
    ddr4 = Memory('ddr4', 'configs/ramulator_ddr4.yaml', line_bytes=64)
    runs = [Run(w, m, grouping=g, coalescer=Coalescer(prefetch=4))
            for m in (Memory.sram(), ddr4) for g in (SHARED, PRIVATE)]
    rows = Runner('./dfsim-ramulator', 'work').sweep(runs)
    write_csv(rows, 'results.csv')

With `caches=` a run puts its tiles behind `cache` directives (one per
group of that grouping, within each region) that share their region's
backend through dfsim's link arbiter; `grouping` then only decides which
tiles share a region, i.e. an address space with its own channels.

Each run is cached under its content hash (every parameter plus the bytes
of the dfsim binary, the workload files and the memory config), so a
rerun skips exactly the runs whose inputs are unchanged and a changed
binary or config can never be mistaken for an old result. Every run is
checked bit-exact against a raw-DFG reference run of the same kernel, as
scripts/mem_sweep.py does.
"""
from .system import (BY_SIDE, LANES, PER_STREAM, PRIVATE, RW_SPLIT, SHARED, CacheBudget, Coalescer, Grouping,
                     Layout, Link, Memory, by_position, by_stream, ramulator_channels)
from .workload import Tile, Workload
from .runner import Run, Runner, geomean, grid, write_csv
from .program import Program, ProgramResult, ProgramRunner

__all__ = ['BY_SIDE', 'LANES', 'PER_STREAM', 'PRIVATE', 'RW_SPLIT', 'SHARED', 'CacheBudget', 'Coalescer',
           'Grouping', 'Layout', 'Link', 'Memory', 'by_position', 'by_stream', 'ramulator_channels', 'Tile', 'Workload', 'Run', 'Runner', 'geomean', 'grid', 'write_csv',
           'Program', 'ProgramResult', 'ProgramRunner']
