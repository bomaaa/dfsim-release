#!/usr/bin/env python3
"""Independent reference interpreter for fft_stockham_radix2_dfg.dot,
transcribed directly from the DOT file's node/edge lists. Used as a
golden-output cross-check for dfsim on a real, externally-generated DFG
(this project's own hand-authored tests all have hand-computable expected
values; this one doesn't, so this script IS the reference).

Reads v0.hex..v11.hex from the given directory (default: cwd) and prints
`<output_node> <hex> <float>` for every opcode=output node, sorted by name
-- the same format dfsim's own output files use, so callers can diff
directly against `<name>.hex` in that directory.
"""
import struct, math, sys, os

def f2h(x):
    return f'{struct.unpack("<I", struct.pack("<f", x))[0]:08X}'

def h2f(bits_int):
    return struct.unpack('<f', struct.pack('<I', bits_int))[0]

nodes = {
    'v0': ('input', None), 'v1': ('input', None), 'v2': ('input', None),
    'v3': ('input', None), 'v4': ('input', None), 'v5': ('input', None),
    'v6': ('input', None), 'v7': ('input', None), 'v8': ('input', None),
    'v9': ('input', None), 'v10': ('input', None), 'v11': ('input', None),
    'vadd': ('fadd', None), 'vsub': ('fsub', None),
    'vadd13': ('fadd', None), 'vsub14': ('fsub', None),
    'store_at_entry__26': ('output', None), 'store_at_entry__27': ('output', None),
    'vconst11': ('const', 0), 'vsub19': ('fsub', None),
    'vconst12': ('const', 1065353216), 'vcall20': ('ffma', None),
    'vconst13': ('const', 2147483648), 'vcall21': ('ffma', None),
    'vadd22': ('fadd', None), 'store_at_entry__33': ('output', None),
    'vconst15': ('const', 2147483648), 'vcall25': ('ffma', None),
    'vadd26': ('fadd', None), 'store_at_entry__37': ('output', None),
    'vadd28': ('fadd', None), 'vsub29': ('fsub', None),
    'vadd30': ('fadd', None), 'vsub31': ('fsub', None),
    'store_at_entry__43': ('output', None), 'store_at_entry__45': ('output', None),
    'vconst19': ('const', 0), 'vsub36': ('fsub', None),
    'vconst20': ('const', 1065353216), 'vcall37': ('ffma', None),
    'vconst21': ('const', 2147483648), 'vcall38': ('ffma', None),
    'vadd39': ('fadd', None), 'store_at_entry__51': ('output', None),
    'vconst23': ('const', 2147483648), 'vcall42': ('ffma', None),
    'vadd43': ('fadd', None), 'store_at_entry__55': ('output', None),
    'vadd45': ('fadd', None), 'vsub46': ('fsub', None),
    'vadd47': ('fadd', None), 'vsub48': ('fsub', None),
    'store_at_entry__61': ('output', None), 'store_at_entry__63': ('output', None),
    'vconst27': ('const', 0), 'vsub53': ('fsub', None),
    'vconst28': ('const', 1065353216), 'vcall54': ('ffma', None),
    'vconst29': ('const', 2147483648), 'vcall55': ('ffma', None),
    'vadd56': ('fadd', None), 'store_at_entry__69': ('output', None),
    'vconst31': ('const', 2147483648), 'vcall59': ('ffma', None),
    'vadd60': ('fadd', None), 'store_at_entry__73': ('output', None),
}

edges = [
    ('v0','vadd13','in0'), ('v0','vsub14','in0'),
    ('v1','vadd30','in0'), ('v1','vsub31','in0'),
    ('v2','vadd47','in0'), ('v2','vsub48','in0'),
    ('v3','vadd13','in2'), ('v3','vsub14','in2'),
    ('v4','vadd30','in2'), ('v4','vsub31','in2'),
    ('v5','vadd47','in2'), ('v5','vsub48','in2'),
    ('v6','vadd','in0'), ('v6','vsub','in0'),
    ('v7','vadd28','in0'), ('v7','vsub29','in0'),
    ('v8','vadd45','in0'), ('v8','vsub46','in0'),
    ('v9','vadd','in2'), ('v9','vsub','in2'),
    ('v10','vadd28','in2'), ('v10','vsub29','in2'),
    ('v11','vadd45','in2'), ('v11','vsub46','in2'),
    ('vadd','store_at_entry__26',None), ('vadd','vcall20','in2'),
    ('vsub','vcall20','in0'),
    ('vadd13','store_at_entry__27',None), ('vadd13','vsub19','in2'), ('vadd13','vcall25','in2'),
    ('vsub14','vcall21','in0'), ('vsub14','vcall25','in0'),
    ('vconst11','vsub19','in0'), ('vsub19','vcall21','in2'),
    ('vconst12','vcall20','in1'),
    ('vcall20','vadd22','in0'), ('vcall20','vadd26','in0'),
    ('vconst13','vcall21','in1'), ('vcall21','vadd22','in2'),
    ('vadd22','store_at_entry__33',None),
    ('vconst15','vcall25','in1'), ('vcall25','vadd26','in2'),
    ('vadd26','store_at_entry__37',None),
    ('vadd28','store_at_entry__43',None), ('vadd28','vcall37','in2'), ('vsub29','vcall37','in0'),
    ('vadd30','store_at_entry__45',None), ('vadd30','vsub36','in2'), ('vadd30','vcall42','in2'),
    ('vsub31','vcall38','in0'), ('vsub31','vcall42','in0'),
    ('vconst19','vsub36','in0'), ('vsub36','vcall38','in2'),
    ('vconst20','vcall37','in1'),
    ('vcall37','vadd39','in0'), ('vcall37','vadd43','in0'),
    ('vconst21','vcall38','in1'), ('vcall38','vadd39','in2'),
    ('vadd39','store_at_entry__51',None),
    ('vconst23','vcall42','in1'), ('vcall42','vadd43','in2'),
    ('vadd43','store_at_entry__55',None),
    ('vadd45','store_at_entry__61',None), ('vadd45','vcall54','in2'), ('vsub46','vcall54','in0'),
    ('vadd47','store_at_entry__63',None), ('vadd47','vsub53','in2'), ('vadd47','vcall59','in2'),
    ('vsub48','vcall55','in0'), ('vsub48','vcall59','in0'),
    ('vconst27','vsub53','in0'), ('vsub53','vcall55','in2'),
    ('vconst28','vcall54','in1'),
    ('vcall54','vadd56','in0'), ('vcall54','vadd60','in0'),
    ('vconst29','vcall55','in1'), ('vcall55','vadd56','in2'),
    ('vadd56','store_at_entry__69',None),
    ('vconst31','vcall59','in1'), ('vcall59','vadd60','in2'),
    ('vadd60','store_at_entry__73',None),
]

in_edges = {}
for f, t, op in edges:
    in_edges.setdefault(t, []).append((f, op))

def operand_num(op):
    return int(op[2:])

def evaluate(name, input_vals, memo):
    if name in memo:
        return memo[name]
    kind, extra = nodes[name]
    if kind == 'input':
        v = input_vals[name]
    elif kind == 'const':
        v = h2f(extra)
    elif kind == 'output':
        (f, _op), = in_edges[name]
        v = evaluate(f, input_vals, memo)
    elif kind in ('fadd', 'fsub'):
        ins = sorted(in_edges[name], key=lambda fo: operand_num(fo[1]))
        a = evaluate(ins[0][0], input_vals, memo)
        b = evaluate(ins[1][0], input_vals, memo)
        v = a + b if kind == 'fadd' else a - b
    elif kind == 'ffma':
        ins = sorted(in_edges[name], key=lambda fo: operand_num(fo[1]))
        a = evaluate(ins[0][0], input_vals, memo)
        b = evaluate(ins[1][0], input_vals, memo)
        c = evaluate(ins[2][0], input_vals, memo)
        v = math.fma(a, b, c)
    else:
        raise ValueError(kind)
    v = struct.unpack('<f', struct.pack('<f', v))[0]
    memo[name] = v
    return v

if __name__ == '__main__':
    d = sys.argv[1] if len(sys.argv) > 1 else '.'
    input_vals = {}
    for i in range(12):
        name = f'v{i}'
        with open(os.path.join(d, f'{name}.hex')) as f:
            bits = int(f.read().strip(), 16)
        input_vals[name] = h2f(bits)
    memo = {}
    outputs = [n for n, (k, _) in nodes.items() if k == 'output']
    for o in sorted(outputs):
        v = evaluate(o, input_vals, memo)
        print(o, f2h(v), v)
