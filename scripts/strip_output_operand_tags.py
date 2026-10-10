#!/usr/bin/env python3
"""Removes the operand= tag from every edge into an output node of a raw DFG.

CGRA-ME's ClusteredMapper cannot route a tagged edge into an output op. Its
router (PathFinder::dijkstraVisit in cgra-me/src/mappers/Pathfinder.cpp)
accepts a path to a function-node sink only if the path passed through a
routing node advertising the edge's operand tag. An output op's sink is an
IO pin (TriState::createMRRG in cgra-me/src/core/Module.cpp), whose input
is a plain routing node with no operand tags at all. So an edge like
'"n16" -> "n17" [operand=in0]' into an output fails on every PathFinder
iteration, and the whole mapping fails after the iteration limit even
though the graph fits. CGRA-ME's own examples leave output edges untagged
(e.g. examples/riken_jump_kernel.dot in the RIKEN CGRA-ME branch); some
DFG generators tag them anyway. An output has exactly one operand, so the tag carries
no information and dropping it changes nothing else.

Never edits in place: always reads one file and writes another. Node ids
are unchanged, so the original DFG remains valid as dfsim's --orig-graph
for the resulting mapped netlist.

Usage:
    strip_output_operand_tags.py <input.dot> <output.dot>

Implementation note: line-based, like override_buffer_depth.py, relying on
the generators' one-statement-per-line output. Output nodes are found by
their opcode attribute, matching any line that declares a node rather than
an edge, so labels containing ']' (e.g. "%arg1[%arg2]") are harmless.
"""

import argparse
import re
import sys

_NODE_ID = r'"?([A-Za-z0-9_.]+)"?'
_NODE_DECL_RE = re.compile(r'^\s*' + _NODE_ID + r'\s*\[')
_EDGE_RE = re.compile(r'^\s*' + _NODE_ID + r'\s*->\s*' + _NODE_ID)
_OUTPUT_OPCODE_RE = re.compile(r'\bopcode="?output"?[\s,\]]')
# An attribute list holding nothing but the tag, e.g. ' [operand=in0]',
# is dropped entirely; otherwise just the tag (and one adjoining comma).
_ONLY_TAG_RE = re.compile(r'\s*\[\s*operand="?\w+"?\s*\]')
_TAG_RE = re.compile(r',\s*operand="?\w+"?|operand="?\w+"?\s*,?\s*')


def strip_tags(lines):
    """Returns (new_lines, number_of_edges_changed)."""
    outputs = set()
    for line in lines:
        m = _NODE_DECL_RE.match(line)
        if m and '->' not in line and _OUTPUT_OPCODE_RE.search(line):
            outputs.add(m.group(1))
    out, changed = [], 0
    for line in lines:
        m = _EDGE_RE.match(line)
        if m and m.group(2) in outputs and 'operand=' in line:
            new = _ONLY_TAG_RE.sub('', line, count=1)
            if new == line:
                new = _TAG_RE.sub('', line, count=1)
            line = new
            changed += 1
        out.append(line)
    return out, changed


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('input')
    ap.add_argument('output')
    args = ap.parse_args()
    with open(args.input) as f:
        lines = f.readlines()
    new_lines, changed = strip_tags(lines)
    with open(args.output, 'w') as f:
        f.writelines(new_lines)
    print(f'{args.output}: removed operand tag from {changed} output edge(s)',
          file=sys.stderr)


if __name__ == '__main__':
    main()
