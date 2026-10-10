#!/usr/bin/env python3
"""Test 12: a real, unmodified DFG dump from an external HLS/dataflow
compiler toolchain (verbatim copy of nbody_dfg.dot), exercising mechanics
beyond test 11's fft_stockham_radix2_dfg.dot: a bare `label="...";`
graph-attribute-assignment statement, a quoted digraph name, an unquoted
attribute value containing a literal '.' (`value=0.0010`), and the
mnemonic "sqrt" (not "fsqrt") for the float square-root op.

This general-purpose reference interpreter parses the DOT file directly
(regex-based, not a full grammar, but sufficient for this dialect) rather
than hand-transcribing node/edge lists -- this graph has ~90 compute
nodes, too many to transcribe reliably by hand. Evaluates the DAG via
memoized recursion, once per input dataflit (a value used by multiple
consumers is just referenced multiple times in a plain interpreter --
no explicit "fork" needed, unlike dfsim's elastic-handshake model).

Usage: reference.py <path-to-graph.dot> <dir-containing-input-hex-files>
Reads <node_name>.hex (one line per dataflit) for every input node and
writes <node_name>.hex for every output node in that same directory,
matching dfsim's own file conventions, so callers can diff directly.
"""
import re, sys, os, math
import numpy as np

np.seterr(all='ignore')  # overflow/div-by-zero/invalid are expected outcomes here, not bugs

def f2h(x):
    # np.float32 saturates to +/-inf on overflow, matching real IEEE-754
    # hardware (and dfsim's C++ float) -- unlike Python's struct.pack,
    # which raises OverflowError instead. Random unconstrained inputs can
    # genuinely overflow float32 range in an fmul/ffma chain; that's
    # expected, not a bug, and must round the same way dfsim's actual
    # arithmetic does.
    return f'{np.float32(x).view(np.uint32):08X}'

def h2f(bits_int):
    return float(np.uint32(bits_int & 0xFFFFFFFF).view(np.float32))

def to_f32(x):
    return float(np.float32(x))

ATTR_RE = re.compile(r'(\w+)\s*=\s*("(?:[^"\\]|\\.)*"|[\w.]+)')
NODE_RE = re.compile(r'^(\w+)\s*\[(.*)\]\s*;?\s*$')
EDGE_RE = re.compile(r'^(\w+)\s*->\s*(\w+)\s*(?:\[(.*)\])?\s*;?\s*$')

def parse_attrs(s):
    out = {}
    for m in ATTR_RE.finditer(s):
        key, val = m.group(1), m.group(2)
        if val.startswith('"'):
            val = val[1:-1]
        out[key] = val
    return out

def parse_dot(path):
    nodes = {}   # name -> attrs dict
    edges = []   # (from, to, operand_or_None)
    with open(path) as f:
        for line in f:
            line = line.strip()
            m = EDGE_RE.match(line)
            if m:
                frm, to, attrs_s = m.group(1), m.group(2), m.group(3)
                attrs = parse_attrs(attrs_s) if attrs_s else {}
                edges.append((frm, to, attrs.get('operand')))
                continue
            m = NODE_RE.match(line)
            if m:
                name, attrs_s = m.group(1), m.group(2)
                nodes[name] = parse_attrs(attrs_s)
                continue
    return nodes, edges

def operand_num(op):
    return int(op[2:])

INT_OPS = {'add', 'sub', 'mul', 'div', 'and', 'or', 'xor', 'not'}

def compute(opcode, args):
    if opcode == 'fadd':
        return args[0] + args[1]
    if opcode == 'fsub':
        return args[0] - args[1]
    if opcode == 'fmul':
        return args[0] * args[1]
    if opcode == 'fdiv':
        # np division (not Python's native /) to get IEEE-754 inf/nan on
        # divide-by-zero instead of Python raising ZeroDivisionError.
        with np.errstate(divide='ignore', invalid='ignore'):
            return float(np.float64(args[0]) / np.float64(args[1]))
    if opcode == 'ffma':
        return math.fma(args[0], args[1], args[2])
    if opcode in ('sqrt', 'fsqrt'):
        return math.sqrt(args[0]) if args[0] >= 0 else float('nan')
    if opcode == 'fexp':
        return math.exp(args[0])
    if opcode == 'flog':
        return math.log(args[0])
    if opcode == 'fsin':
        return math.sin(args[0])
    if opcode == 'fcos':
        return math.cos(args[0])
    if opcode == 'ftan':
        return math.tan(args[0])
    raise ValueError(f"unhandled float opcode {opcode}")

def main():
    dot_path = sys.argv[1]
    d = sys.argv[2] if len(sys.argv) > 2 else '.'

    nodes, edges = parse_dot(dot_path)
    in_edges = {}
    for frm, to, op in edges:
        in_edges.setdefault(to, []).append((frm, op))

    input_names = [n for n, a in nodes.items() if a.get('opcode', '').lower() == 'input']
    input_lines = {}
    for n in input_names:
        with open(os.path.join(d, f'{n}.hex')) as f:
            input_lines[n] = [ln.strip() for ln in f if ln.strip()]
    flit_count = len(next(iter(input_lines.values()))) if input_lines else 0
    for n, lines in input_lines.items():
        if len(lines) != flit_count:
            raise ValueError(f"input {n} has {len(lines)} lines, expected {flit_count}")

    def evaluate(name, flit, memo):
        if name in memo:
            return memo[name]
        attrs = nodes[name]
        opcode = attrs['opcode'].lower()
        if opcode == 'input':
            v = h2f(int(input_lines[name][flit], 16))
        elif opcode == 'const':
            v = h2f(int(attrs['constVal']))
        elif opcode == 'output':
            (frm, _op), = in_edges[name]
            v = evaluate(frm, flit, memo)
        else:
            ins = in_edges.get(name, [])
            if len(ins) > 1 and all(op is not None for _, op in ins):
                ins = sorted(ins, key=lambda fo: operand_num(fo[1]))
            args = [evaluate(frm, flit, memo) for frm, _op in ins]
            if opcode in INT_OPS:
                raise ValueError(f"integer op {opcode} not expected in this graph")
            v = compute(opcode, args)
            v = to_f32(v)  # round-trip through float32, saturating on overflow
        memo[name] = v
        return v

    outputs = sorted(n for n, a in nodes.items() if a.get('opcode', '').lower() == 'output')
    out_lines = {o: [] for o in outputs}
    for flit in range(flit_count):
        memo = {}
        for o in outputs:
            v = evaluate(o, flit, memo)
            bits = int(np.float32(v).view(np.uint32))
            out_lines[o].append(f'{bits:08X}')
            print(f'flit={flit}', o, f2h(v), v)
    for o in outputs:
        with open(os.path.join(d, f'{o}.hex'), 'w') as f:
            f.write('\n'.join(out_lines[o]) + '\n')

if __name__ == '__main__':
    main()
