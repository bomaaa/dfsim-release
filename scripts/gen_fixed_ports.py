#!/usr/bin/env python3
"""Writes a CGRA-ME --fixed-ports file pinning a DFG's input/output ops to
chosen elastic_RIKEN IO sites, by placement policy.

On elastic_RIKEN every IO site is a potential load/store tile, and which
tiles share a memory channel is a property of the physical array edge they
sit on. Letting the mapper place IO freely makes that grouping an accident
of placement; pinning the IO ops makes it a controlled experiment variable:

  rw_sides  inputs (loads) on the top and left edges, outputs (stores) on
            the bottom and right edges -- a tile's edge alone tells you
            whether it reads or writes
  mixed     every edge carries both, loads and stores alternating along it,
            in proportion to the edge's length

Within an edge, ops are spread evenly rather than packed into the first
sites, so the mapper isn't forced to funnel every stream through one
corner. Ops are taken in numeric node-id order (n4 before n17), so the
assignment is deterministic for a given DFG.

Output format is cgrame's: one "<op>:<mrrg node>" line per op, e.g.
"n4:io_top_3.IOPin.io" (cgrame rejects blank lines). cgrame only honors the
file together with --gen-testbench or --gen-visual.

Usage:
    gen_fixed_ports.py <kernel_dfg.dot> <policy> <out.txt> [--rows 8] [--cols 16]

Exits 2 (no file written) if the DFG has more inputs or outputs than the
policy's edges can hold.
"""

import argparse
import re
import sys

_NODE_DECL_RE = re.compile(r'^\s*"?([A-Za-z0-9_.]+)"?\s*\[')
_OPCODE_RE = re.compile(r'\bopcode="?(input|output)"?[\s,\]]')


def io_ops(dfg_path):
    ins, outs = [], []
    with open(dfg_path) as f:
        for line in f:
            if '->' in line:
                continue
            m, op = _NODE_DECL_RE.match(line), _OPCODE_RE.search(line)
            if m and op:
                (ins if op.group(1) == 'input' else outs).append(m.group(1))
    key = lambda n: [int(t) if t.isdigit() else t for t in re.split(r'(\d+)', n)]
    return sorted(ins, key=key), sorted(outs, key=key)


def spread(k, length):
    """k distinct, evenly spaced indices in [0, length)."""
    return sorted({min(length - 1, int((i + 0.5) * length / k)) for i in range(k)})


def split(n, capacities):
    """Largest-remainder split of n items across capacities, in proportion
    to capacity and never exceeding any. Returns None if n doesn't fit."""
    total = sum(capacities)
    if n > total:
        return None
    exact = [n * c / total for c in capacities]
    counts = [int(e) for e in exact]
    order = sorted(range(len(capacities)), key=lambda i: exact[i] - counts[i], reverse=True)
    for i in order[:n - sum(counts)]:
        counts[i] += 1
    return counts


def assign(ins, outs, policy, rows, cols):
    sides = {'top': cols, 'left': rows, 'bottom': cols, 'right': rows}
    pins = []
    if policy == 'rw_sides':
        for ops, edge_names in ((ins, ('top', 'left')), (outs, ('bottom', 'right'))):
            counts = split(len(ops), [sides[s] for s in edge_names])
            if counts is None:
                return None
            it = iter(ops)
            for side, k in zip(edge_names, counts):
                pins += [(next(it), side, idx) for idx in spread(k, sides[side])] if k else []
    elif policy == 'mixed':
        names = list(sides)
        caps = [sides[s] for s in names]
        n_in = split(len(ins), caps)
        n_out = split(len(outs), caps)
        if n_in is None or n_out is None:
            return None
        it_in, it_out = iter(ins), iter(outs)
        for side, ki, ko, cap in zip(names, n_in, n_out, caps):
            if ki + ko > cap:
                return None
            # Alternate L,S,L,S... while both remain, then the leftovers.
            seq = []
            for j in range(max(ki, ko)):
                if j < ki: seq.append(next(it_in))
                if j < ko: seq.append(next(it_out))
            pins += [(op, side, idx) for op, idx in zip(seq, spread(len(seq), cap))] if seq else []
    else:
        raise ValueError(policy)
    return pins


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('dfg')
    ap.add_argument('policy', choices=['rw_sides', 'mixed'])
    ap.add_argument('output')
    ap.add_argument('--rows', type=int, default=8)
    ap.add_argument('--cols', type=int, default=16)
    args = ap.parse_args()
    ins, outs = io_ops(args.dfg)
    pins = assign(ins, outs, args.policy, args.rows, args.cols)
    if pins is None:
        print(f'{args.dfg}: {len(ins)} inputs / {len(outs)} outputs do not fit policy '
              f'{args.policy} on {args.rows}x{args.cols}', file=sys.stderr)
        sys.exit(2)
    with open(args.output, 'w') as f:
        f.writelines(f'{op}:io_{side}_{idx}.IOPin.io\n' for op, side, idx in pins)


if __name__ == '__main__':
    main()
