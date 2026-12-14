#!/usr/bin/env python3
"""dfsim side of the whole-fabric check (cgrame-vanilla-fabric).

usage: dfsim_side.py --dfsim DFSIM --preset P --ins IN0,IN1 --outs OUT0,OUT1
                     --hex A.hex,B.hex --files a.hex,b.hex [--gates G0,G1,G2,G3] [--no-data]
                     -- GRAPH_ARGS...

Runs dfsim (GRAPH_ARGS: --graph ... [--mapped --orig-graph ...]) once per
scenario of scenarios.h with each port's duty gate as --io-config
rate=duty, and prints the transfers at the IO ports from --trace exactly
like the RTL drivers: <scenario> <port> <cycle> <data>. --ins/--outs are
the graph's port node names in RTL port order; --hex are copied to the
input file names the graph expects (--files). --no-data prints '-' for
output data (RTL whose FP cores carry no data path).
"""
import argparse
import csv
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def scenarios():
    text = open(os.path.join(HERE, "scenarios.h")).read()
    pair = r"\{(\d+),\s*(\d+)\}"
    row = (r'\{"(\w+)",\s*\{' + pair + r",\s*" + pair + r"\},\s*\{" + pair + r",\s*" + pair + r"\}\}")
    for m in re.finditer(row, text):
        g = [m.group(1)] + [int(x) for x in m.groups()[1:]]
        yield g[0], [(g[1], g[2]), (g[3], g[4])], [(g[5], g[6]), (g[7], g[8])]


def main():
    ap = argparse.ArgumentParser()
    for a in ("--dfsim", "--preset", "--ins", "--outs", "--hex", "--files"):
        ap.add_argument(a, required=True)
    ap.add_argument("--gates", help="--io-config names of IN0,IN1,OUT0,OUT1 if not the port "
                    "node names (a mapped netlist keys --io-config by original DFG id)")
    ap.add_argument("--no-data", action="store_true")
    ap.add_argument("graph", nargs=argparse.REMAINDER)
    o = ap.parse_args()
    ins, outs = o.ins.split(","), o.outs.split(",")
    gates = o.gates.split(",") if o.gates else ins + outs
    graph = [x for x in o.graph if x != "--"]
    # Graph files are given relative to the caller; dfsim runs in a temp dir.
    graph = [os.path.abspath(x) if os.path.exists(x) else x for x in graph]
    for name, in_duty, out_duty in scenarios():
        with tempfile.TemporaryDirectory() as d:
            for src, dst in zip(o.hex.split(","), o.files.split(",")):
                shutil.copy(src, os.path.join(d, dst))
            with open(os.path.join(d, "io.txt"), "w") as f:
                for node, (a, p) in zip(gates, in_duty + out_duty):
                    f.write(f"{node} rate=duty active={a} period={p}\n")
            r = subprocess.run([os.path.abspath(o.dfsim)] + graph +
                               ["--primitives", o.preset, "--io-config", "io.txt", "--trace", "trace.csv"],
                               cwd=d, capture_output=True, text=True)
            if r.returncode != 0:
                sys.exit(f"{name}: dfsim failed\n{r.stdout}{r.stderr}")
            port = {(n, "out"): (i, 0) for i, n in enumerate(ins)}
            port.update({(n, "in"): (i, 1) for i, n in enumerate(outs)})
            fired = []
            for row in csv.DictReader(open(os.path.join(d, "trace.csv"))):
                key = (row["node"], row["direction"])
                if key in port and row["valid"] == "1" and row["ready"] == "1":
                    fired.append((int(row["cycle"]),) + port[key] + (int(row["data"], 16),))
            # The RTL drivers' order: per cycle, per port index, input then output.
            for cycle, p, is_out, data in sorted(fired):
                shown = "-" if is_out and o.no_data else f"{data:08X}"
                print(f"{name} {'out' if is_out else 'in'}{p} {cycle} {shown}")


if __name__ == "__main__":
    main()
