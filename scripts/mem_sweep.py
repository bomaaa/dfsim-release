#!/usr/bin/env python3
"""Simulates one mapped kernel with every IO pin turned into a load/store
tile, across memory models and LS-tile groupings, and checks each run.

Every IO op of the mapped netlist becomes a memory-mapped port (dfsim
--io-config mem=load/store): input i streams array i from memory, output j
writes array j back. The arrays are laid out back to back, 4 KiB aligned,
the way a program would allocate them, so concurrent streams genuinely
compete for DRAM rows and banks.

A *grouping* decides which tiles share a memory channel (dfsim region,
one independent backend instance each):

  shared    every tile on one channel
  rw_split  all loads on one channel, all stores on another
  by_side   one channel per array edge the tiles sit on (top/bottom/left/
            right, read off the mapped IO pin names) -- so how reads and
            writes mix per channel depends on where the IO was placed,
            which gen_fixed_ports.py can pin down
  private   every tile its own channel (no inter-tile contention)

A *layout* decides where each stream lives:

  per-stream  every IO op its own contiguous array (the default)
  lanes       ops named l<lane>_<id> (lane-replicated DFGs) share one
              array per <id>: lane l's i-th token is element i*k + l of k
              lanes, the layout a program batching transactions across
              lanes would use, so the lanes of one stream read neighbouring
              words

With --coalesce, every DRAM region gets dfsim's line coalescing
(line_bytes= from --line-bytes for that memory, plus --coalesce-args).

A *memory* is either 'sram' (timing=fixed, LATENCY-cycle loads, no shared
backend, so grouping can't matter and only one run is made) or a Ramulator2
config exported by configs/ramulator_*.py.

Correctness is checked on every run, not assumed: each store region is
dumped after the run and every output array compared word for word
against the raw-DFG reference run's output stream (--ref-dir, produced by
plain dfsim --random-inputs on the original DFG, whose input streams also
seed the memory images).

Appends one CSV row per run to --csv (header written if the file is new).

Usage:
    mem_sweep.py --mapped mapped.dot --orig kernel_dfg.dot --ref-dir REF \\
        --dfsim ./dfsim-ramulator --work DIR --csv results.csv \\
        --memory sram=fixed:1 --memory ddr4=configs/ramulator_ddr4.yaml ... \\
        [--grouping shared ...] [--label kernel=gelu --label placement=free]
"""

import argparse
import csv
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gen_fixed_ports import io_ops  # noqa: E402

GROUPINGS = ('shared', 'rw_split', 'by_side', 'private')
_IO_PIN_RE = re.compile(
    r'^\s*"\d+:io_(top|bottom|left|right)_(\d+)\.IOPin\.io"\s*\[.*?maps_to_op="?([A-Za-z0-9_.]+)"?')
_CYCLES_RE = re.compile(r'^Cycles to drain[^:]*:\s*(\d+)', re.M)


def mapped_pins(mapped_path):
    pins = {}
    with open(mapped_path) as f:
        for line in f:
            m = _IO_PIN_RE.match(line)
            if m:
                pins[m.group(3)] = (m.group(1), int(m.group(2)))
    return pins


def read_hex(path):
    with open(path) as f:
        return [l.strip() for l in f if l.strip()]


def region_of(op, is_load, side, grouping):
    return {'shared': 'mem',
            'rw_split': 'rd' if is_load else 'wr',
            'by_side': side,
            'private': 't_' + op}[grouping]


def run_one(args, ins, outs, pins, place, ref, mem_name, mem_spec, grouping, run_dir):
    os.makedirs(run_dir, exist_ok=True)
    sram = mem_spec.startswith('fixed:')
    regions = {}
    for op in ins + outs:
        regions.setdefault(region_of(op, op in ins, pins[op][0], grouping), []).append(op)

    coalesce = ''
    if args.coalesce and not sram:
        line_bytes = dict(item.split('=', 1) for item in args.line_bytes).get(mem_name)
        if not line_bytes:
            sys.exit(f'--coalesce needs --line-bytes {mem_name}=<transaction bytes>')
        coalesce = f' line_bytes={line_bytes} {args.coalesce_args}'.rstrip()
    lines = []
    for r in sorted(regions):
        lines.append(f'region {r} timing=fixed' if sram else
                     f'region {r} timing=ramulator config={os.path.abspath(mem_spec)} '
                     f'clock_ns={args.clock_ns}{coalesce}')
    for op in ins + outs:
        r = region_of(op, op in ins, pins[op][0], grouping)
        kind = 'load' if op in ins else 'store'
        extra = f' max_outstanding={args.max_outstanding}' if kind == 'load' else ''
        if sram and kind == 'load':
            extra += f' latency={mem_spec.split(":", 1)[1]}'
        base, step = place[op]
        lines.append(f'{op} mem={kind} dimx={args.tokens} incx=1 ldx={step} startx=0 '
                     f'base=0x{base:x} region={r}{extra}')
    with open(os.path.join(run_dir, 'io_config.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')

    cmd = [os.path.abspath(args.dfsim), '--graph', os.path.abspath(args.mapped), '--mapped',
           '--orig-graph', os.path.abspath(args.orig), '--io-config', 'io_config.txt',
           '--stats', '--stats-out', 'stats.csv', '--quiet', '--max-cycles', str(args.max_cycles)]
    if args.primitives:
        cmd += ['--primitives', args.primitives]
    for r, ops in sorted(regions.items()):
        loads = [o for o in ops if o in ins]
        if loads:
            with open(os.path.join(run_dir, f'init_{r}.txt'), 'w') as f:
                for o in loads:
                    f.writelines(f'{place[o][0] + 4 * place[o][1] * i:08X}:{v}\n' for i, v in enumerate(ref[o]))
            cmd += ['--mem-init', f'{r}=init_{r}.txt']
        if any(o in outs for o in ops):
            cmd += ['--mem-dump', f'{r}=dump_{r}.txt']

    t0 = time.time()
    p = subprocess.run(cmd, cwd=run_dir, capture_output=True, text=True)
    wall = time.time() - t0
    with open(os.path.join(run_dir, 'dfsim.log'), 'w') as f:
        f.write(p.stdout + p.stderr)
    m = _CYCLES_RE.search(p.stdout)
    cycles = int(m.group(1)) if m else ''

    correct = 'no'
    if p.returncode == 0:
        correct = 'yes'
        for r, ops in regions.items():
            outs_here = [o for o in ops if o in outs]
            if not outs_here:
                continue
            dump = {}
            with open(os.path.join(run_dir, f'dump_{r}.txt')) as f:
                for l in f:
                    l = l.split('#')[0].strip()
                    if l:
                        a, d = l.split(':')
                        dump[int(a, 16)] = d.upper()
            for o in outs_here:
                if any(dump.get(place[o][0] + 4 * place[o][1] * i) != v.upper() for i, v in enumerate(ref[o])):
                    correct = 'no'

    tot = {'ld_issued': 0, 'ld_outstanding_stall': 0, 'ld_backend_stall': 0,
           'st_write': 0, 'st_backend_stall': 0}
    sp = os.path.join(run_dir, 'stats.csv')
    if os.path.exists(sp):
        with open(sp) as f:
            for row in csv.DictReader(f):
                n = lambda k: int(row[k] or 0)
                if row['kind'] == 'mem_load':
                    tot['ld_issued'] += n('mem_issued')
                    tot['ld_outstanding_stall'] += n('outstanding_stall')
                    tot['ld_backend_stall'] += n('backend_stall')
                elif row['kind'] == 'mem_store':
                    tot['st_write'] += n('mem_write')
                    tot['st_backend_stall'] += n('backend_stall')
    return dict(memory=mem_name, grouping=grouping if not sram else '-',
                channels=len(regions) if not sram else '-', loads=len(ins), stores=len(outs),
                exit=p.returncode, cycles=cycles, correct=correct, wall_s=f'{wall:.2f}', **tot)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--mapped', required=True)
    ap.add_argument('--orig', required=True)
    ap.add_argument('--ref-dir', required=True)
    ap.add_argument('--dfsim', required=True)
    ap.add_argument('--work', required=True)
    ap.add_argument('--csv', required=True)
    ap.add_argument('--memory', action='append', required=True,
                    help='name=fixed:<latency> (SRAM) or name=<ramulator .yaml>')
    ap.add_argument('--grouping', action='append', choices=GROUPINGS)
    ap.add_argument('--label', action='append', default=[], help='key=value column(s) to prepend')
    ap.add_argument('--tokens', type=int, default=1000)
    ap.add_argument('--clock-ns', type=float, default=1.0)
    ap.add_argument('--max-outstanding', type=int, default=8)
    ap.add_argument('--max-cycles', type=int, default=5_000_000)
    ap.add_argument('--layout', choices=('per-stream', 'lanes'), default='per-stream')
    ap.add_argument('--coalesce', action='store_true', help='line-granular coalescing on DRAM regions')
    ap.add_argument('--line-bytes', action='append', default=[], metavar='MEMORY=BYTES',
                    help='DRAM transaction size per memory name (DDR4/DDR5 64, GDDR6/HBM2/HBM3/LPDDR5 32)')
    ap.add_argument('--primitives', help='dfsim --primitives preset or file (default: dfsim\'s default)')
    ap.add_argument('--coalesce-args', default='', help='extra region keys, e.g. "prefetch=4 line_buffer=8"')
    args = ap.parse_args()
    groupings = args.grouping or list(GROUPINGS)
    labels = dict(l.split('=', 1) for l in args.label)

    ins, outs = io_ops(args.orig)
    pins = mapped_pins(args.mapped)
    missing = [o for o in ins + outs if o not in pins]
    if missing:
        sys.exit(f'{args.mapped}: no IO pin found for {missing}')
    # place[op] = (byte address of the op's first token, word step between tokens)
    if args.layout == 'per-stream':
        groups = [[op] for op in ins + outs]
    else:
        keyed = {}
        for op in ins + outs:
            m = re.match(r'^l(\d+)_(.+)$', op)
            keyed.setdefault(m.group(2) if m else op, []).append((int(m.group(1)) if m else 0, op))
        groups = [[op for _, op in sorted(members)] for members in keyed.values()]
    place, next_base = {}, 0
    for group in groups:
        for lane, op in enumerate(group):
            place[op] = (next_base + 4 * lane, len(group))
        next_base += (args.tokens * len(group) * 4 + 4095) // 4096 * 4096
    ref = {op: read_hex(os.path.join(args.ref_dir, op + '.hex')) for op in ins + outs}
    if any(len(v) != args.tokens for v in ref.values()):
        sys.exit(f'{args.ref_dir}: reference streams are not all {args.tokens} long')

    rows = []
    for spec in args.memory:
        name, path = spec.split('=', 1)
        for g in (['shared'] if path.startswith('fixed:') else groupings):
            row = run_one(args, ins, outs, pins, place, ref, name, path, g,
                          os.path.join(args.work, f'{name}_{g}'))
            rows.append({**labels, **row})
            print(' '.join(f'{k}={v}' for k, v in rows[-1].items()), flush=True)

    new = not os.path.exists(args.csv)
    with open(args.csv, 'a', newline='') as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        if new:
            w.writeheader()
        w.writerows(rows)


if __name__ == '__main__':
    main()
