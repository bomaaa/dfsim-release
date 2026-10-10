#!/usr/bin/env python3
"""Renders a CGRA-ME mapped netlist's PE grid, labeling each used PE with
its operator (cross-referenced from the original DFG), coloring every
actually-routed connection by which *datapath* it belongs to, and filling
each PE by which *unrolled loop copy* its ALU belongs to.

Same PE/io grid layout and coordinate convention as scripts/stats_heatmap.py
(see that file's docstring), but a different purpose: this isn't a
--stats-out heatmap, it's a structural map of the mapping itself -- what
operator sits where, and how values actually flow between them.

Datapath edge coloring: naively coloring every routed edge independently
makes a busy crossbar (a PE used purely for routing, with several
*unrelated* values passing through alongside whatever it computes)
unreadable -- lots of same-looking arrows in and out of one box with no
way to tell which wire continues as which. Instead, a "datapath" is a
maximal run of edges carrying the *same* value: it starts where a value
is created (a true source -- an io input pin or an immediate/constant,
i.e. any node with no producer at all in the netlist -- or an ALU's
output) and continues through however many forks, crossbars, muxes,
registers, and buffers route or duplicate it *unchanged*, ending only
where the value is consumed (an ALU's operand input) or leaves the
fabric (an io output pin). Every edge in one run gets the same color; a
brand new color starts only immediately after an ALU produces a new
value. A fork's fan-out branches all keep the fork's own incoming color,
since they're still the same value.

Iteration node coloring: for a fully-unrolled loop kernel, each PE's fill
color reflects which unrolled copy it belongs to, using the original
DFG's own cgra_iteration attribute (one color per distinct value seen --
e.g. "arg2", "arg2+1", ... -- never assumed to follow any particular
naming pattern, since a different unroll/mapping pass may tag copies
however it likes). Only a PE's own ALU node is consulted -- there's
exactly one ALU per PE, and unlike a boundary io/constant node it almost
always carries the tag directly when the DFG uses cgra_iteration at all
-- no propagation from neighbors. A PE with no active ALU, or whose ALU's
DFG node has no cgra_iteration tag (e.g. a kernel that doesn't use the
attribute at all), keeps the ordinary flat "has an opcode" fill color.
This is independent of, and drawn alongside, the datapath edge coloring
above, so both are visible at once.

Usage:
    mapping_visualizer.py --graph mapped.dot --orig-graph raw_dfg.dot \\
        -o mapping [--rows R] [--cols C] [--seed N] [--no-render]
"""
import argparse
import colorsys
import re
import subprocess
import sys
from collections import deque

_PE_RE = re.compile(r'pe_c(\d+)_r(\d+)')
_IO_RE = re.compile(r'io_(top|bottom|left|right)_(\d+)')
# One node declaration or edge per line -- same assumption as
# scripts/override_buffer_depth.py and scripts/stats_heatmap.py -- but
# tolerant of whitespace around the punctuation (leading indentation,
# a space before '[', spaces around '->'): CGRA-ME doesn't always emit
# the same tight, unindented style (compare a benchmarks/*_mapped.dot
# against e.g. a netlist with `"a" -> "b";` and 2-space indentation --
# both are real CGRA-ME output, just from different configs/versions).
_MAPPED_NODE_RE = re.compile(r'^\s*"([^"]+)"\s*\[(.*)\];\s*$')
_MAPPED_EDGE_RE = re.compile(r'^\s*"([^"]+)"\s*->\s*"([^"]+)";\s*$')
_DFG_NODE_RE = re.compile(r'^\s*("[^"]*"|[\w.:]+)\s*\[(.*)\]\s*;\s*$')

SPACING = 1.5  # inches between adjacent grid positions, for neato's pos=
NO_OP_FILL = '#f5f5f5'


def node_owner(name):
    """The 'pe_<c>_<r>' or 'io_<side>_<n>' id owning a (possibly deeply
    nested) node name, or None if it belongs to neither."""
    m = _PE_RE.search(name)
    if m:
        return f'pe_{m.group(1)}_{m.group(2)}'
    m = _IO_RE.search(name)
    if m:
        return f'io_{m.group(1)}_{m.group(2)}'
    return None


def is_alu_node(name):
    return name.endswith('.fpunit_Riken')


def parse_attrs(attr_text):
    """'k1=v1, k2="v 2", k3=v3' -> {'k1': 'v1', 'k2': 'v 2', 'k3': 'v3'}.
    Good enough for this project's machine-generated attribute lists
    (no nested brackets, values are bare tokens or simple quoted strings)."""
    attrs = {}
    for part in re.split(r',\s*(?=[\w]+=)', attr_text):
        m = re.match(r'([\w]+)=(.*)$', part.strip())
        if not m:
            continue
        k, v = m.group(1), m.group(2).strip()
        if v.startswith('"') and v.endswith('"'):
            v = v[1:-1]
        attrs[k] = v
    return attrs


def load_mapped(graph_path):
    """Returns (node_attrs, succ, pred, all_edge_nodes) -- node_attrs is
    keyed by full node name (declarations only); succ/pred are the full
    sub-node-level directed adjacency built from every edge line."""
    node_attrs = {}
    succ = {}
    pred = {}
    all_edge_nodes = set()
    with open(graph_path) as f:
        for line in f:
            m = _MAPPED_NODE_RE.match(line)
            if m:
                node_attrs[m.group(1)] = parse_attrs(m.group(2))
                continue
            m = _MAPPED_EDGE_RE.match(line)
            if m:
                a, b = m.group(1), m.group(2)
                succ.setdefault(a, []).append(b)
                pred.setdefault(b, []).append(a)
                all_edge_nodes.add(a)
                all_edge_nodes.add(b)
    return node_attrs, succ, pred, all_edge_nodes


def load_dfg_attrs(dfg_path):
    """node id -> its full attribute dict, from the original raw-DFG .dot
    file (opcode for PE labeling, cgra_iteration for --color-by
    iteration)."""
    result = {}
    with open(dfg_path) as f:
        for line in f:
            m = _DFG_NODE_RE.match(line)
            if not m:
                continue
            name = m.group(1).strip('"')
            result[name] = parse_attrs(m.group(2))
    return result


# maps_to_val values look like "n149_out" / "Node0x..._dup2_out" (a VALUE
# reference: base id + optional duplication suffix + trailing "_out");
# maps_to_op values look like "n149" / "Node0x..._dup2" (an OPERATION/NODE
# reference: no "_out"). Both resolve to the same original-DFG node id once
# stripped. Mirrors src/mapped_graph.cpp's resolve_orig_id exactly, since
# it's the same CGRA-ME convention dfsim's own loader already relies on.
def resolve_orig_id(s):
    if s.endswith('_out'):
        s = s[:-4]
    m = re.match(r'^(.*)_dup\d+$', s)
    if m:
        s = m.group(1)
    return s


def assign_datapath_colors(succ, pred, all_edge_nodes):
    """edge (a, b) -> color index. See the module docstring for the
    "datapath" definition. Colors are assigned in a stable order (by first
    discovery) so --seed only controls the color *palette*, not which run
    gets which index -- reruns with the same seed are reproducible."""
    edge_color = {}
    next_color = [0]

    start_edges = []
    for a in sorted(all_edge_nodes):
        outs = succ.get(a, [])
        if is_alu_node(a):
            start_edges.extend((a, b) for b in outs)
        elif a not in pred:  # no producer anywhere -> true source (io pin, immediate/const)
            start_edges.extend((a, b) for b in outs)

    for start in start_edges:
        if start in edge_color:
            continue
        color = next_color[0]
        next_color[0] += 1
        queue = deque([start])
        while queue:
            u, v = queue.popleft()
            if (u, v) in edge_color:
                continue
            edge_color[(u, v)] = color
            if is_alu_node(v):
                continue  # v consumes this value; a new run starts at v's own output edge
            for w in succ.get(v, []):
                if (v, w) not in edge_color:
                    queue.append((v, w))

    return edge_color, next_color[0]


def palette(n, seed):
    """n visually-distinct colors via golden-angle hue stepping, offset by
    seed so a different --seed gives a different-looking (but still
    reproducible) palette without needing true randomness."""
    colors = []
    hue = (seed % 997) / 997.0
    for _ in range(n):
        hue = (hue + 0.6180339887) % 1.0
        r, g, b = colorsys.hsv_to_rgb(hue, 0.65, 0.85)
        colors.append('#{:02x}{:02x}{:02x}'.format(round(r * 255), round(g * 255), round(b * 255)))
    return colors


def pe_exists(all_names, col, row):
    prefix = f'pe_c{col}_r{row}.'
    return any(prefix in name for name in all_names)


def infer_array_size(all_names):
    max_c = max_r = -1
    for name in all_names:
        m = _PE_RE.search(name)
        if m:
            max_c = max(max_c, int(m.group(1)))
            max_r = max(max_r, int(m.group(2)))
    if max_c < 0:
        raise SystemExit("error: no 'pe_c<N>_r<M>' node found in the mapped netlist")
    return max_r + 1, max_c + 1


def grid_pos(col, row, rows):
    x = col * SPACING
    y = (rows - 1 - row) * SPACING  # row 0 at the top
    return x, y


def render(node_attrs, succ, pred, all_edge_nodes, dfg_attrs, rows, cols, seed, out_dot_path):
    all_names = set(node_attrs) | all_edge_nodes
    edge_color, n_colors = assign_datapath_colors(succ, pred, all_edge_nodes)
    colors = palette(n_colors, seed)

    # Collapse sub-node edges to (owner_src, owner_dst, color) -> hop count,
    # same spirit as stats_heatmap.py's compute_used_edges but split by
    # datapath color instead of merged into one generic "used" edge.
    owner_edges = {}
    for (a, b), color in edge_color.items():
        oa, ob = node_owner(a), node_owner(b)
        if oa and ob and oa != ob:
            key = (oa, ob, color)
            owner_edges[key] = owner_edges.get(key, 0) + 1
    used_pairs = {(oa, ob) for (oa, ob, _c) in owner_edges}

    # One label per PE: its ALU's opcode, cross-referenced through
    # maps_to_op into the original DFG -- only for ALUs that actually
    # appear in the routed netlist (declared-but-dead ALUs are skipped).
    # One iteration tag per PE, same ALU's DFG node, when it carries one
    # (only that one node is consulted -- no propagation from neighbors --
    # since there's exactly one ALU per PE and, unlike a boundary
    # io/constant node, it's essentially always the kind of node that
    # carries the tag directly when the DFG uses cgra_iteration at all;
    # see the module docstring's "Iteration node coloring" section). A
    # kernel that doesn't use the attribute at all just leaves every PE
    # untagged here, same as a PE with no active ALU.
    pe_label = {}
    pe_iter = {}
    for name, attrs in node_attrs.items():
        if not is_alu_node(name) or name not in all_edge_nodes:
            continue
        owner = node_owner(name)
        raw_ref = attrs.get('maps_to_op')
        orig_id = resolve_orig_id(raw_ref) if raw_ref else None
        orig_attrs = dfg_attrs.get(orig_id, {})
        pe_label[owner] = orig_attrs.get('opcode', '?') if orig_id else '?'
        tag = orig_attrs.get('cgra_iteration')
        if tag:
            pe_iter[owner] = tag

    # A separate palette from the datapath edge colors above (offset seed
    # so the two don't coincidentally start on the same hue) -- fill color
    # and edge color are independent visual channels, shown together.
    iter_tags = sorted(set(pe_iter.values()))
    iter_palette = palette(len(iter_tags), seed + 1)
    iter_color = dict(zip(iter_tags, iter_palette))

    lines = ['digraph cgra_mapping {', '  layout=neato;', '  node [shape=box, style=filled];']

    def emit_pe(c, r):
        x, y = grid_pos(c, r, rows)
        nid = f'pe_{c}_{r}'
        if not pe_exists(all_names, c, r):
            lines.append(f'  {nid} [pos="{x},{y}!", label="", style=dashed, '
                          f'fillcolor=white, width=0.4, height=0.4];')
            return
        op = pe_label.get(nid)
        label = f'{c},{r}\\n{op}' if op else f'{c},{r}'
        if nid in pe_iter:
            fill = iter_color[pe_iter[nid]]
        elif op:
            fill = '#ffe9a8'
        else:
            fill = NO_OP_FILL
        lines.append(f'  {nid} [pos="{x},{y}!", label="{label}", fillcolor="{fill}", '
                      f'width=1.0, height=0.8, fontsize=9];')

    for c in range(cols):
        for r in range(rows):
            emit_pe(c, r)

    io_exists = set()
    for side, count in (('top', cols), ('bottom', cols), ('left', rows), ('right', rows)):
        for i in range(count):
            if any(f'io_{side}_{i}.' in n for n in all_names):
                io_exists.add((side, i))

    def emit_io(side, index, x, y):
        nid = f'io_{side}_{index}'
        if (side, index) not in io_exists:
            lines.append(f'  {nid} [pos="{x},{y}!", label="", style=dashed, '
                          f'fillcolor=white, width=0.3, height=0.2, shape=ellipse];')
            return
        label = f'{side[0].upper()}{index}'
        lines.append(f'  {nid} [pos="{x},{y}!", label="{label}", fillcolor=white, '
                      f'width=0.6, height=0.4, fontsize=7, shape=ellipse];')

    for c in range(cols):
        x, _ = grid_pos(c, 0, rows)
        emit_io('top', c, x, rows * SPACING)
        emit_io('bottom', c, x, -SPACING)
    for r in range(rows):
        _, y = grid_pos(0, r, rows)
        emit_io('left', r, -SPACING, y)
        emit_io('right', r, cols * SPACING, y)

    # Plain gray structural grid, suppressed wherever a real datapath edge
    # (any color) already connects that pair -- same rule as
    # stats_heatmap.py's render_cgra_diagram.
    def is_used(a, b):
        return (a, b) in used_pairs or (b, a) in used_pairs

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

    # One colored, arrowed edge per (owner pair, datapath color) -- distinct
    # colors between the same two boxes are drawn as separate parallel
    # edges rather than merged, since they really are different values.
    for (oa, ob, color), count in owner_edges.items():
        label_attr = f', label="{count}"' if count > 1 else ''
        c = colors[color]
        lines.append(f'  {oa} -> {ob} [color="{c}", dir=forward, arrowsize=0.6, '
                      f'penwidth=1.6{label_attr}];')

    lines.append('}')
    with open(out_dot_path, 'w') as f:
        f.write('\n'.join(lines) + '\n')

    print(f'{rows}x{cols} array: {len(pe_label)} PE(s) labeled with an operator, '
          f'{n_colors} datapath(s), {len(owner_edges)} colored connection(s) drawn', file=sys.stderr)
    if pe_iter:
        print(f'  {len(pe_iter)} PE(s) colored by iteration ({len(iter_tags)} distinct value(s))',
              file=sys.stderr)


def render_png(dot_path, png_path):
    try:
        subprocess.run(['neato', '-Tpng', dot_path, '-o', png_path],
                        check=True, capture_output=True, text=True)
        print(f'wrote {png_path}', file=sys.stderr)
    except FileNotFoundError:
        print(f'note: "neato" not found on PATH -- skipping PNG render, {dot_path} is still valid',
              file=sys.stderr)
    except subprocess.CalledProcessError as e:
        print(f'note: neato failed to render {dot_path}:\n{e.stderr}', file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--graph', required=True, help='CGRA-ME mapped netlist')
    ap.add_argument('--orig-graph', required=True, help='the raw DFG the mapping was produced from, '
                                                          'for opcode lookup via maps_to_op')
    ap.add_argument('--rows', type=int, help='array row count (inferred if omitted)')
    ap.add_argument('--cols', type=int, help='array column count (inferred if omitted)')
    ap.add_argument('--seed', type=int, default=0, help='varies the color palette')
    ap.add_argument('-o', '--output', default='mapping', help='output basename (writes <name>.dot '
                                                                'and, unless --no-render, <name>.png)')
    ap.add_argument('--no-render', action='store_true', help="don't invoke graphviz; .dot file only")
    args = ap.parse_args()

    node_attrs, succ, pred, all_edge_nodes = load_mapped(args.graph)
    dfg_attrs = load_dfg_attrs(args.orig_graph)
    all_names = set(node_attrs) | all_edge_nodes
    rows = args.rows
    cols = args.cols
    if rows is None or cols is None:
        inferred_rows, inferred_cols = infer_array_size(all_names)
        rows = rows or inferred_rows
        cols = cols or inferred_cols
        print(f'inferred array size: {rows} rows x {cols} cols (pass --rows/--cols to override)',
              file=sys.stderr)

    out_dot = f'{args.output}.dot'
    render(node_attrs, succ, pred, all_edge_nodes, dfg_attrs, rows, cols, args.seed, out_dot)
    if not args.no_render:
        render_png(out_dot, f'{args.output}.png')


if __name__ == '__main__':
    main()
