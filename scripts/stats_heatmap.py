#!/usr/bin/env python3
"""Renders a --stats-out CSV as a colored heatmap over a dfsim graph.

Two modes, auto-detected from the stats CSV's node names:

  Raw DFG (small graphs): colors every node of the original .dot file
  in place and writes a new .dot (plus, by default, a rendered PNG via
  `dot`). Every node is shown -- raw DFGs are small enough that this is
  useful, unlike a full CGRA-ME mapped netlist.

  Mapped CGRA netlist (large graphs): outputting the whole netlist with
  colors would be unreadable (thousands of nodes). Instead this draws a
  *simplified* diagram: one box per PE, arranged in a column x row grid
  with io modules on all four sides, laid out with Graphviz `neato` using
  pinned (x,y) coordinates -- and colors ONE role at a time (e.g. only
  "buffA" across every PE, or only the ALU) by ONE metric, so you can
  directly compare e.g. distributed input buffers vs. a unified output
  buffer across the whole array without the picture turning into noise.

PE/io coordinate convention (confirmed against a real CGRA-ME mapped
netlist, tests/14_nbody_mapped/mapped.dot):
    pe_c<C>_r<R>   -- PE at column C, row R
    io_top_<C>     -- connects to pe_c<C>_r0            (row 0 = top)
    io_bottom_<C>  -- connects to pe_c<C>_r<max_row>     (last row = bottom)
    io_left_<R>    -- connects to pe_c0_r<R>             (col 0 = left)
    io_right_<R>   -- connects to pe_c<max_col>_r<R>     (last col = right)
Every direct PE-to-PE edge observed in that real netlist fell within the
8 queen-move neighbor offsets -- but this script draws whatever inter-PE
edges actually appear in the netlist, rather than assuming a fixed mesh,
since the interconnect topology isn't guaranteed to be exactly that on
every PE variant.

Usage:
    # Raw DFG: color every node by a stats column or a curated metric.
    stats_heatmap.py --graph graph.dot --stats stats.csv \\
        --metric alu-starvation-pct -o heatmap

    # Mapped CGRA netlist: one role at a time. --graph is optional here --
    # pass the mapped netlist too to additionally draw the actually-routed
    # PE<->PE / PE<->io connections as colored, directed (arrowed) edges
    # over the plain gray structural grid; omit it for the grid alone.
    stats_heatmap.py --graph mapped.dot --stats stats.csv \\
        --metric occupancy-pct --role buffA -o heatmap
        [--rows R] [--cols C]   # optional; inferred from the stats CSV if omitted

    stats_heatmap.py --list-metrics
"""

import argparse
import csv
import re
import subprocess
import sys


# --------------------------------------------------------------------------
# Metrics: a name maps to a function(row: dict[str, str]) -> float | None.
# `row` is one line of the --stats-out CSV, keyed by its header (name, kind,
# op, depth, firing, backpressured, starved_all, ..., occupancy_avg, ...).
# None means "not applicable to this node" (e.g. asking for an ALU metric
# on a buffer) -- rendered as a distinct "no data" color, not the low end
# of the scale.
#
# `--metric` also accepts any raw column name directly (e.g. "occupancy_avg",
# "stalled", "starved_all") if it isn't one of the curated names below --
# see resolve_metric().
#
# To add a new curated metric: write a function with the same signature (or
# use the pct()/ratio_of_depth() factories below for the common shapes) and
# add it to METRICS.
# --------------------------------------------------------------------------

def _num(row, col):
    v = row.get(col, '')
    if v is None or v == '':
        return None
    return float(v)


def pct(numerator_col, denom_cols):
    """% of (sum of denom_cols) that numerator_col accounts for. denom_cols
    should be a set of mutually-exclusive per-cycle counters that together
    cover every cycle for this node kind (e.g. an ALU's firing/
    backpressured/starved_all/starved_partial), so their sum is the node's
    total observed cycle count -- avoids needing --stats' total-cycles
    number as a separate input."""
    def f(row):
        num = _num(row, numerator_col)
        if num is None:
            return None
        total = 0.0
        saw_any = False
        for c in denom_cols:
            v = _num(row, c)
            if v is not None:
                total += v
                saw_any = True
        if not saw_any or total == 0:
            return None
        return 100.0 * num / total
    return f


def occupancy_pct(row):
    """Buffer/register average occupancy as a % of its own depth."""
    avg = _num(row, 'occupancy_avg')
    depth = _num(row, 'depth')
    if avg is None or not depth:
        return None
    return 100.0 * avg / depth


ALU_TOTAL_COLS = ['firing', 'backpressured', 'starved_all', 'starved_partial']
BUFFER_TOTAL_COLS = ['empty', 'full', 'partial']
FORK_TOTAL_COLS = ['firing', 'waiting_on_sibling', 'idle']
SOURCE_TOTAL_COLS = ['flowing', 'blocked_backpressure', 'idle', 'exhausted']

METRICS = {
    'alu-starvation-pct': pct('starved_all', ALU_TOTAL_COLS),
    'alu-partial-starvation-pct': pct('starved_partial', ALU_TOTAL_COLS),
    'alu-backpressure-pct': pct('backpressured', ALU_TOTAL_COLS),
    'alu-utilization-pct': pct('firing', ALU_TOTAL_COLS),
    'buffer-full-pct': pct('full', BUFFER_TOTAL_COLS),
    'buffer-empty-pct': pct('empty', BUFFER_TOTAL_COLS),
    'buffer-stall-pct': pct('stalled', BUFFER_TOTAL_COLS),
    'occupancy-pct': occupancy_pct,
    'fork-wait-pct': pct('waiting_on_sibling', FORK_TOTAL_COLS),
    'source-backpressure-pct': pct('blocked_backpressure', SOURCE_TOTAL_COLS),
}


def resolve_metric(name, fieldnames):
    if name in METRICS:
        return METRICS[name]
    if name in fieldnames:
        return lambda row: _num(row, name)
    raise SystemExit(
        f"error: '{name}' is neither a curated metric ({', '.join(sorted(METRICS))}) "
        f"nor a column in the stats CSV ({', '.join(fieldnames)})")


# --------------------------------------------------------------------------
# Color mapping: blue (low) -> yellow (mid) -> red (high), linear per
# channel between the three anchors. Nodes with no value for the chosen
# metric get a flat neutral gray, distinct from "low value".
# --------------------------------------------------------------------------

NO_DATA_COLOR = '#dddddd'
_ANCHORS = [(0.0, (60, 90, 200)), (0.5, (255, 221, 87)), (1.0, (210, 40, 40))]


def value_to_color(value, vmin, vmax):
    if value is None:
        return NO_DATA_COLOR
    t = 0.5 if vmax <= vmin else (value - vmin) / (vmax - vmin)
    t = min(1.0, max(0.0, t))
    for (t0, c0), (t1, c1) in zip(_ANCHORS, _ANCHORS[1:]):
        if t0 <= t <= t1:
            frac = 0.0 if t1 == t0 else (t - t0) / (t1 - t0)
            rgb = tuple(round(c0[i] + frac * (c1[i] - c0[i])) for i in range(3))
            return '#{:02x}{:02x}{:02x}'.format(*rgb)
    return NO_DATA_COLOR


# --------------------------------------------------------------------------
# Stats CSV loading + mode detection
# --------------------------------------------------------------------------

_PE_RE = re.compile(r'pe_c(\d+)_r(\d+)')


def load_stats(path):
    with open(path, newline='') as f:
        reader = csv.DictReader(f)
        rows = {row['name']: row for row in reader}
        return rows, reader.fieldnames


def detect_mode(stats):
    return 'cgra' if any(_PE_RE.search(name) for name in stats) else 'dfg'


def infer_array_size(stats):
    max_c = max_r = -1
    for name in stats:
        m = _PE_RE.search(name)
        if m:
            max_c = max(max_c, int(m.group(1)))
            max_r = max(max_r, int(m.group(2)))
    if max_c < 0:
        raise SystemExit("error: no 'pe_c<N>_r<M>' node found in the stats CSV; "
                          "pass --rows/--cols explicitly")
    return max_r + 1, max_c + 1


# --------------------------------------------------------------------------
# Raw DFG mode: color every node of the original .dot file in place.
# --------------------------------------------------------------------------

# Matches a single node declaration line: NAME (bare identifier or a quoted
# string) followed by an attribute list, e.g. `add0 [opcode=add];` or
# `"0:pe_c9_r2.buffA.buffer0"[name=..., ...];`. Deliberately does not match
# an edge line (`a -> b [...]`) since the text between line-start and `[`
# would then contain "->" and fail the strict single-token name pattern.
# Assumes one declaration per line, matching every raw-DFG .dot file this
# project has seen (hand-authored fixtures and real external DFG dumps
# alike) -- a multi-line declaration would simply pass through unmodified.
_DFG_NODE_RE = re.compile(r'^(\s*)("[^"]*"|[\w.:]+)(\s*)\[([^\]]*)\](\s*;\s*)$')


def apply_dfg_heatmap(graph_path, stats, metric_fn, out_dot_path):
    values = {name: metric_fn(row) for name, row in stats.items()}
    real = [v for v in values.values() if v is not None]
    vmin, vmax = (min(real), max(real)) if real else (0.0, 0.0)

    matched = 0
    with open(graph_path) as f:
        lines = f.readlines()
    out_lines = []
    for line in lines:
        m = _DFG_NODE_RE.match(line)
        if not m:
            out_lines.append(line)
            continue
        indent, raw_name, gap, attrs, tail = m.groups()
        name = raw_name.strip('"')
        if name not in values:
            out_lines.append(line)
            continue
        matched += 1
        color = value_to_color(values[name], vmin, vmax)
        new_attrs = f'{attrs}, style=filled, fillcolor="{color}"' if attrs else \
            f'style=filled, fillcolor="{color}"'
        out_lines.append(f'{indent}{raw_name}{gap}[{new_attrs}]{tail}\n'.rstrip('\n') + '\n')

    with open(out_dot_path, 'w') as f:
        f.writelines(out_lines)
    print(f'colored {matched}/{len(stats)} node(s) from the stats CSV '
          f'(range {vmin:.3g}..{vmax:.3g})', file=sys.stderr)
    return 'dot'  # graphviz engine to render this with


# --------------------------------------------------------------------------
# Mapped CGRA mode: a simplified, from-scratch PE-grid diagram.
# --------------------------------------------------------------------------

ROLE_PATTERNS = {
    'buffA': re.compile(r'\.buffA\.buffer\d+$'),
    'buffB': re.compile(r'\.buffB\.buffer\d+$'),
    'buffC': re.compile(r'\.buffC\.buffer\d+$'),
    'buffOut': re.compile(r'\.buffOut\.buffer\d+$'),
    'reg': re.compile(r'\.reg$'),
    'alu': re.compile(r'\.fpunit_Riken$'),
}

SPACING = 1.5  # inches between adjacent grid positions, for neato's pos=


def find_pe_node(stats, col, row, role_re):
    prefix = f'pe_c{col}_r{row}.'
    for name in stats:
        if prefix in name and role_re.search(name):
            return name
    return None


def pe_exists(stats, col, row):
    prefix = f'pe_c{col}_r{row}.'
    return any(prefix in name for name in stats)


_IO_RE = re.compile(r'io_(top|bottom|left|right)_(\d+)')
# One mapped-netlist edge declaration per line, e.g.
# `"0:pe_c5_r5.out3"->"0:pe_c4_r5.in1";` -- verified against a real netlist
# (tests/14_nbody_mapped/mapped.dot): always quoted names, no attribute
# list, one per line (same machine-generated-format assumption
# scripts/override_buffer_depth.py already relies on). Tolerant of
# whitespace around the punctuation -- leading indentation and spaces
# around `->` -- since not every CGRA-ME config/version emits the same
# tight, unindented style (gemv_mapped.dot, unlike nbody's, has both).
_MAPPED_EDGE_RE = re.compile(r'^\s*"([^"]+)"\s*->\s*"([^"]+)";\s*$')


def node_owner(name):
    """The 'pe_<c>_<r>' or 'io_<side>_<n>' id owning a (possibly deeply
    nested) node name, or None if it belongs to neither -- e.g.
    '0:pe_c7_r2.FuncUnit.FuncUnit_FPALU.in_a' -> 'pe_7_2'."""
    m = _PE_RE.search(name)
    if m:
        return f'pe_{m.group(1)}_{m.group(2)}'
    m = _IO_RE.search(name)
    if m:
        return f'io_{m.group(1)}_{m.group(2)}'
    return None


def compute_used_edges(graph_path):
    """Reads a mapped netlist's raw edges and collapses each one to
    (owner(from), owner(to)) -- i.e. which PE/io box actually talks to
    which. Multiple sub-node-level edges between the same two boxes (the
    common case: several wires cross between two adjacent PEs) collapse
    into one entry, counted. Edges internal to a single PE/io (both
    endpoints share an owner, e.g. a buffer feeding its own PE's ALU) are
    dropped -- this is a per-PE/io *connectivity* view, not a full netlist
    trace. An edge that passes through routing resources owned by an
    intermediate PE (rather than a single direct hop) shows up as two
    separate used edges through that PE, not one edge bypassing it -- a
    deliberate simplification (see the module docstring's confirmed
    single-hop finding for why this hasn't mattered on real netlists
    checked so far)."""
    used = {}
    with open(graph_path) as f:
        for line in f:
            m = _MAPPED_EDGE_RE.match(line)
            if not m:
                continue
            src_owner = node_owner(m.group(1))
            dst_owner = node_owner(m.group(2))
            if src_owner and dst_owner and src_owner != dst_owner:
                used[(src_owner, dst_owner)] = used.get((src_owner, dst_owner), 0) + 1
    return used


def grid_pos(col, row, rows):
    x = col * SPACING
    y = (rows - 1 - row) * SPACING  # row 0 at the top
    return x, y


def render_cgra_diagram(stats, metric_fn, role, rows, cols, out_dot_path, used_edges=None):
    if role not in ROLE_PATTERNS and role != 'io':
        raise SystemExit(f"error: unknown --role '{role}' (known: io, {', '.join(ROLE_PATTERNS)})")

    values = {}
    for c in range(cols):
        for r in range(rows):
            node = None if role == 'io' else find_pe_node(stats, c, r, ROLE_PATTERNS[role])
            if node:
                values[(c, r)] = metric_fn(stats[node])
    io_values = {}
    io_exists = set()
    io_re = re.compile(r'\.IOPin\.io$')
    for side, count in (('top', cols), ('bottom', cols), ('left', rows), ('right', rows)):
        for i in range(count):
            prefix = f'io_{side}_{i}.'
            if not any(prefix in n for n in stats):
                continue
            io_exists.add((side, i))
            if role == 'io':
                node = next((n for n in stats if prefix in n and io_re.search(n)), None)
                if node:
                    io_values[(side, i)] = metric_fn(stats[node])

    real = [v for v in list(values.values()) + list(io_values.values()) if v is not None]
    vmin, vmax = (min(real), max(real)) if real else (0.0, 0.0)

    # digraph (not graph): "used" edges below are directional (arrowed),
    # per the netlist's own real from->to direction; the plain structural
    # grid lines just use dir=none to look like undirected context lines.
    lines = ['digraph cgra_heatmap {', '  layout=neato;', '  node [shape=box, style=filled];']

    def emit_pe(c, r):
        x, y = grid_pos(c, r, rows)
        nid = f'pe_{c}_{r}'
        if not pe_exists(stats, c, r):
            lines.append(f'  {nid} [pos="{x},{y}!", label="", style=dashed, '
                          f'fillcolor=white, width=0.4, height=0.4];')
            return
        v = values.get((c, r))
        if role == 'io':
            color = NO_DATA_COLOR  # PEs aren't colored when visualizing an io role
            label = f'{c},{r}'
        elif (c, r) not in values:
            color = NO_DATA_COLOR
            label = f'{c},{r}\\n(no {role})'
        else:
            color = value_to_color(v, vmin, vmax)
            label = f'{c},{r}\\n{v:.3g}' if v is not None else f'{c},{r}\\nn/a'
        lines.append(f'  {nid} [pos="{x},{y}!", label="{label}", fillcolor="{color}", '
                      f'width=1.0, height=0.8, fontsize=9];')

    for c in range(cols):
        for r in range(rows):
            emit_pe(c, r)

    def emit_io(side, index, x, y):
        nid = f'io_{side}_{index}'
        if (side, index) not in io_exists:
            lines.append(f'  {nid} [pos="{x},{y}!", label="", style=dashed, '
                          f'fillcolor=white, width=0.3, height=0.2, shape=ellipse];')
            return
        v = io_values.get((side, index))
        color = value_to_color(v, vmin, vmax) if role == 'io' else 'white'
        label = f'{side[0].upper()}{index}' + (f'\\n{v:.3g}' if role == 'io' and v is not None else '')
        lines.append(f'  {nid} [pos="{x},{y}!", label="{label}", fillcolor="{color}", '
                      f'width=0.6, height=0.4, fontsize=7, shape=ellipse];')

    for c in range(cols):
        x, _ = grid_pos(c, 0, rows)
        emit_io('top', c, x, rows * SPACING)
        emit_io('bottom', c, x, -SPACING)
    for r in range(rows):
        _, y = grid_pos(0, r, rows)
        emit_io('left', r, -SPACING, y)
        emit_io('right', r, cols * SPACING, y)

    # Structural grid/io adjacency: plain, undirected-looking (dir=none)
    # light gray context lines from the coordinate convention itself, for
    # whichever pairs have NO real connection in either direction -- pure
    # array-layout scaffolding. A pair that's actually used (in used_edges,
    # in either direction -- checked both ways since it's a directed dict)
    # skips its gray placeholder entirely and only gets the colored,
    # arrowed edge(s) below, so a used connection is never drawn twice.
    # Diagonal (queen-move) connections only ever appear as "used" edges --
    # the structural grid itself is orthogonal-only, kept as a scaffold.
    def is_used(a, b):
        return bool(used_edges) and ((a, b) in used_edges or (b, a) in used_edges)

    lines.append('  edge [color="#bbbbbb", style=solid, dir=none, arrowsize=0.6];')
    for c in range(cols):
        for r in range(rows):
            if c + 1 < cols and not is_used(f'pe_{c}_{r}', f'pe_{c+1}_{r}'):
                lines.append(f'  pe_{c}_{r} -> pe_{c+1}_{r};')
            if r + 1 < rows and not is_used(f'pe_{c}_{r}', f'pe_{c}_{r+1}'):
                lines.append(f'  pe_{c}_{r} -> pe_{c}_{r+1};')
    for c in range(cols):
        if not is_used(f'io_top_{c}', f'pe_{c}_0'):
            lines.append(f'  io_top_{c} -> pe_{c}_0;')
        if not is_used(f'io_bottom_{c}', f'pe_{c}_{rows-1}'):
            lines.append(f'  io_bottom_{c} -> pe_{c}_{rows-1};')
    for r in range(rows):
        if not is_used(f'io_left_{r}', f'pe_0_{r}'):
            lines.append(f'  io_left_{r} -> pe_0_{r};')
        if not is_used(f'io_right_{r}', f'pe_{cols-1}_{r}'):
            lines.append(f'  io_right_{r} -> pe_{cols-1}_{r};')

    if used_edges:
        lines.append('  edge [color="#1f5fa8", style=solid, dir=forward, arrowsize=0.6, '
                      'penwidth=1.4];')
        for (src, dst), count in used_edges.items():
            # src/dst are 'pe_<c>_<r>' or 'io_<side>_<n>' -- both already
            # match the node ids emitted above, so no further lookup needed.
            label = f' [label="{count}"]' if count > 1 else ''
            lines.append(f'  {src} -> {dst}{label};')

    lines.append('}')
    with open(out_dot_path, 'w') as f:
        f.write('\n'.join(lines) + '\n')

    n_colored = sum(1 for v in values.values() if v is not None) + \
        sum(1 for v in io_values.values() if v is not None)
    used_note = f', {len(used_edges)} used connection(s) drawn' if used_edges is not None else \
        ' (pass --graph to also draw actually-routed connections)'
    print(f'{rows}x{cols} array, role={role}: {n_colored} box(es) with data '
          f'(range {vmin:.3g}..{vmax:.3g}){used_note}', file=sys.stderr)
    return 'neato'


# --------------------------------------------------------------------------

def render_png(dot_path, png_path, engine):
    try:
        subprocess.run([engine, '-Tpng', dot_path, '-o', png_path],
                        check=True, capture_output=True, text=True)
        print(f'wrote {png_path}', file=sys.stderr)
    except FileNotFoundError:
        print(f'note: "{engine}" not found on PATH -- skipping PNG render, {dot_path} is still valid',
              file=sys.stderr)
    except subprocess.CalledProcessError as e:
        print(f'note: {engine} failed to render {dot_path}:\n{e.stderr}', file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                  formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--graph', help='the .dot file the stats were collected on: required in raw DFG '
                                     'mode; optional in CGRA mode, where passing the mapped netlist '
                                     'additionally draws its actually-routed PE/io connections as '
                                     'colored, directed edges over the plain structural grid')
    ap.add_argument('--stats', help='--stats-out CSV to visualize')
    ap.add_argument('--metric', help='a curated metric name or a raw stats CSV column')
    ap.add_argument('--role', help='CGRA mode only: which per-PE element to visualize '
                                    '(io, alu, buffA, buffB, buffC, buffOut, reg)')
    ap.add_argument('--rows', type=int, help='CGRA mode: array row count (inferred if omitted)')
    ap.add_argument('--cols', type=int, help='CGRA mode: array column count (inferred if omitted)')
    ap.add_argument('-o', '--output', default='heatmap', help='output basename (writes <name>.dot '
                                                                'and, unless --no-render, <name>.png)')
    ap.add_argument('--no-render', action='store_true', help="don't invoke graphviz; .dot file only")
    ap.add_argument('--list-metrics', action='store_true', help='print curated metric names and exit')
    args = ap.parse_args()

    if args.list_metrics:
        for name in sorted(METRICS):
            print(name)
        return

    if not args.stats or not args.metric:
        ap.error('--stats and --metric are required (unless --list-metrics)')

    stats, fieldnames = load_stats(args.stats)
    metric_fn = resolve_metric(args.metric, fieldnames)
    mode = detect_mode(stats)
    out_dot = f'{args.output}.dot'

    if mode == 'dfg':
        if args.role:
            ap.error('--role only applies to a mapped CGRA netlist; this stats CSV looks like a '
                      'raw DFG run (no "pe_c<N>_r<M>" node names found)')
        if not args.graph:
            ap.error('--graph is required in raw DFG mode')
        engine = apply_dfg_heatmap(args.graph, stats, metric_fn, out_dot)
    else:
        if not args.role:
            ap.error(f"--role is required in CGRA mode (known: io, {', '.join(ROLE_PATTERNS)})")
        rows = args.rows
        cols = args.cols
        if rows is None or cols is None:
            inferred_rows, inferred_cols = infer_array_size(stats)
            rows = rows or inferred_rows
            cols = cols or inferred_cols
            print(f'inferred array size: {rows} rows x {cols} cols (pass --rows/--cols to override)',
                  file=sys.stderr)
        used_edges = compute_used_edges(args.graph) if args.graph else None
        engine = render_cgra_diagram(stats, metric_fn, args.role, rows, cols, out_dot, used_edges)

    if not args.no_render:
        render_png(out_dot, f'{args.output}.png', engine)


if __name__ == '__main__':
    main()
