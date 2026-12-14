#!/usr/bin/env bash
# Regression suite for dfsim, covering §9 of the spec. Run from the repo
# root (or via `make test`). Requires ./dfsim to already be built.
set -u
cd "$(dirname "$0")/.."

DFSIM=./dfsim
PASS=0
FAIL=0
mkdir -p tmp

echo "=== ElasticFifo isolated unit test ==="
g++ -std=c++17 -Wall -Wextra -o tests/elastic_fifo_test tests/elastic_fifo_test.cpp
if ./tests/elastic_fifo_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: ElasticFifo unit test"
fi

echo "=== AddressGenerator isolated unit test ==="
g++ -std=c++17 -Wall -Wextra -o tests/addr_gen_test tests/addr_gen_test.cpp
if ./tests/addr_gen_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: AddressGenerator unit test"
fi

echo "=== MemLoadNode/MemStoreNode unit test ==="
g++ -std=c++17 -Wall -Wextra -O0 -g -o tests/mem_node_test tests/mem_node_test.cpp \
  build/default/mem_load_node.o build/default/mem_store_node.o build/default/mem_image.o
if ./tests/mem_node_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: MemLoadNode/MemStoreNode unit test"
fi

echo "=== LineTimingModel unit test ==="
g++ -std=c++17 -Wall -Wextra -O0 -g -o tests/line_timing_model_test tests/line_timing_model_test.cpp \
  build/default/line_timing_model.o
if ./tests/line_timing_model_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: LineTimingModel unit test"
fi

echo "=== LinkArbiter/LinkPort unit test ==="
g++ -std=c++17 -Wall -Wextra -O0 -g -o tests/link_arbiter_test tests/link_arbiter_test.cpp \
  build/default/link_arbiter.o
if ./tests/link_arbiter_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: LinkArbiter unit test"
fi

echo "=== SpmTimingModel / accumulating store unit test ==="
g++ -std=c++17 -Wall -Wextra -O0 -g -o tests/spm_timing_model_test tests/spm_timing_model_test.cpp \
  build/default/spm_timing_model.o build/default/line_timing_model.o
if ./tests/spm_timing_model_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: SpmTimingModel unit test"
fi

echo "=== Primitive implementations (buffer/fork/FU variants, presets) unit test ==="
g++ -std=c++17 -Wall -Wextra -O0 -g -o tests/primitives_test tests/primitives_test.cpp \
  $(ls build/default/*.o | grep -v '/main\.o$')
if ./tests/primitives_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: primitives unit test"
fi

echo "=== Fork chain drain-timing regression ==="
g++ -std=c++17 -Wall -Wextra -O0 -g -o tests/fork_chain_test tests/fork_chain_test.cpp \
  build/default/source_node.o build/default/sink_node.o build/default/buffer_node.o build/default/fork_node.o
if ./tests/fork_chain_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: fork chain drain-timing regression"
fi

expect_exit() {
  local name="$1" expected="$2"; shift 2
  local out
  out=$("$@" 2>&1)
  local actual=$?
  if [ "$actual" -eq "$expected" ]; then
    PASS=$((PASS + 1))
    echo "PASS: $name (exit $actual)"
  else
    FAIL=$((FAIL + 1))
    echo "FAIL: $name (expected exit $expected, got $actual)"
    echo "$out" | sed 's/^/    /'
  fi
}

check_file() {
  local name="$1" file="$2" expected="$3"
  if [ ! -f "$file" ]; then
    FAIL=$((FAIL + 1)); echo "FAIL: $name (missing $file)"; return
  fi
  local actual
  actual=$(tr 'a-f' 'A-F' < "$file")
  expected=$(printf '%s' "$expected" | tr 'a-f' 'A-F')
  if [ "$actual" = "$expected" ]; then
    PASS=$((PASS + 1)); echo "PASS: $name"
  else
    FAIL=$((FAIL + 1))
    echo "FAIL: $name"
    echo "  expected: $(echo "$expected" | tr '\n' ' ')"
    echo "  actual:   $(echo "$actual" | tr '\n' ' ')"
  fi
}

echo "=== 1: straight pipe ==="
expect_exit "01 drains" 0 $DFSIM --graph tests/01_straight_pipe/graph.dot
check_file "01 sink contents" tests/01_straight_pipe/out0.hex \
"00000001
00000002
00000003
00000004
00000005"

echo "=== 2: single ALU, known latency ==="
expect_exit "02 drains" 0 $DFSIM --graph tests/02_single_alu/graph.dot
check_file "02 sums" tests/02_single_alu/out0.hex \
"0000000B
00000016
00000021
0000002C"

echo "=== 3: back-to-back throughput ==="
expect_exit "03 drains" 0 $DFSIM --graph tests/03_throughput/graph.dot

echo "=== 4: fork fan-out, unequal backpressure ==="
expect_exit "04 drains" 0 $DFSIM --graph tests/04_fork_backpressure/graph.dot
check_file "04 sink_a (no drop/dup)" tests/04_fork_backpressure/out_a.hex \
"00000001
00000002
00000003
00000004
00000005"
check_file "04 sink_b sums" tests/04_fork_backpressure/out_b.hex \
"0000000B
00000016
00000021
0000002C
00000037"

echo "=== 5: feedback loop / running-sum accumulator ==="
# Expected exit 2, not 0: once src0 exhausts, the last sum's feedback edge
# can never drain again (see the comment in graph.dot) -- that's the
# correct, unavoidable outcome for a finite-source accumulator built from
# purely static dataflow primitives, not a bug.
expect_exit "05 reports (expected) deadlock after final sum" 2 \
  $DFSIM --graph tests/05_feedback/graph.dot --max-cycles 30
check_file "05 running sums 1,3,6,10,15" tests/05_feedback/out0.hex \
"00000001
00000003
00000006
0000000A
0000000F"

echo "=== 6: load-time rejection / acceptance ==="
expect_exit "06 non-fork fan-out auto-forked" 0 $DFSIM --graph tests/06_rejections/bad_fanout.dot
check_file "06 auto-fork replicates to both sinks" tests/06_rejections/out_bf_a.hex "00000001"
check_file "06 auto-fork replicates to both sinks (2)" tests/06_rejections/out_bf_b.hex "00000001"
expect_exit "06 missing port=b rejected" 1 $DFSIM --graph tests/06_rejections/missing_port_b.dot
expect_exit "06 type=join rejected" 1 $DFSIM --graph tests/06_rejections/type_join.dot
expect_exit "06 all-combinational loop rejected" 1 $DFSIM --graph tests/06_rejections/all_combinational_loop.dot
expect_exit "06 valid loop w/ buffer accepted at load (deadlocks at runtime)" 2 \
  $DFSIM --graph tests/06_rejections/valid_loop_with_buffer.dot --max-cycles 20

echo "=== 7: integer divide-by-zero fatal path ==="
expect_exit "07 div/0 is fatal" 3 $DFSIM --graph tests/07_div_zero/graph.dot

echo "=== 8: float domain values pass through ==="
expect_exit "08 fsqrt(neg) not fatal" 0 $DFSIM --graph tests/08_float_domain/graph.dot
check_file "08 NaN bit pattern" tests/08_float_domain/out0.hex "FFC00000"

echo "=== 9: deadlock detection ==="
expect_exit "09 deadlock reported" 2 $DFSIM --graph tests/09_deadlock/graph.dot --max-cycles 15

echo "=== 10: 3-operand FMA ==="
expect_exit "10 drains" 0 $DFSIM --graph tests/10_fma/graph.dot
check_file "10 true single-rounded fma + sanity check" tests/10_fma/out0.hex \
"385C8AAB
41200000"
expect_exit "10 join genuinely waits on all 3 operands" 0 $DFSIM --graph tests/10_fma/graph_join.dot
check_file "10 join result correct despite delayed port c" tests/10_fma/out_join.hex \
"385C8AAB
41200000"
expect_exit "10 fma missing an inbound edge rejected" 1 $DFSIM --graph tests/10_fma/missing_port_c.dot
expect_exit "10 fma duplicate port rejected" 1 $DFSIM --graph tests/10_fma/fma_duplicate_port.dot
expect_exit "10 port=a/port=c on binary op ranks correctly" 0 $DFSIM --graph tests/10_fma/port_c_on_binary.dot
check_file "10 rank-based slot assignment wires correctly" tests/10_fma/out_badport.hex \
"7F7DAB8E
80400000"

echo "=== 11: real external DFG (fft_stockham_radix2) ==="
(cd tests/11_external_dfg && ../../dfsim --graph graph.dot > /dev/null 2>&1)
sim_exit=$?
if [ "$sim_exit" -ne 0 ]; then
  FAIL=$((FAIL + 1)); echo "FAIL: 11 external DFG drains (exit $sim_exit)"
else
  PASS=$((PASS + 1)); echo "PASS: 11 external DFG drains (exit 0)"
  if python3 - <<'PYEOF'
import subprocess, sys
ref = subprocess.run(['python3', 'reference.py', '.'], cwd='tests/11_external_dfg',
                      capture_output=True, text=True)
ok = True
for line in ref.stdout.strip().splitlines():
    name, expected, _ = line.split()
    with open(f'tests/11_external_dfg/{name}.hex') as f:
        actual = f.read().strip().upper()
    if actual != expected:
        print(f"MISMATCH {name}: expected={expected} actual={actual}")
        ok = False
sys.exit(0 if ok else 1)
PYEOF
  then
    PASS=$((PASS + 1)); echo "PASS: 11 all 12 outputs match independent reference interpreter"
  else
    FAIL=$((FAIL + 1)); echo "FAIL: 11 all 12 outputs match independent reference interpreter"
  fi
fi

echo "=== 12: real external DFG (nbody), with --random-inputs ==="
OUT_AX=tests/12_nbody_dfg/Node0x55b384226670.hex
OUT_AY=tests/12_nbody_dfg/Node0x55b3842288b0.hex
OUT_AZ=tests/12_nbody_dfg/Node0x55b38422aaf0.hex
rm -f tests/12_nbody_dfg/Node0x*.hex
(cd tests/12_nbody_dfg && ../../dfsim --graph graph.dot --random-inputs 7 --seed 314 > /dev/null 2>&1)
sim_exit=$?
if [ "$sim_exit" -ne 0 ]; then
  FAIL=$((FAIL + 1)); echo "FAIL: 12 external DFG drains with --random-inputs (exit $sim_exit)"
else
  PASS=$((PASS + 1)); echo "PASS: 12 external DFG drains with --random-inputs (exit 0)"
  cp "$OUT_AX" tmp/12_dfsim_ax.hex
  cp "$OUT_AY" tmp/12_dfsim_ay.hex
  cp "$OUT_AZ" tmp/12_dfsim_az.hex
  python3 tests/12_nbody_dfg/reference.py tests/12_nbody_dfg/graph.dot tests/12_nbody_dfg \
    > tmp/12_ref.txt 2>&1
  if diff -q tmp/12_dfsim_ax.hex "$OUT_AX" > /dev/null && \
     diff -q tmp/12_dfsim_ay.hex "$OUT_AY" > /dev/null && \
     diff -q tmp/12_dfsim_az.hex "$OUT_AZ" > /dev/null
  then
    PASS=$((PASS + 1)); echo "PASS: 12 all 3 outputs (7 flits each) match independent reference interpreter"
  else
    FAIL=$((FAIL + 1)); echo "FAIL: 12 all 3 outputs match independent reference interpreter"
  fi
fi

echo "=== 14: --mapped (real CGRA-ME netlist, nbody) ==="
MD=tests/14_nbody_mapped
rm -f "$MD"/Node0x*.hex
(cd "$MD" && ../../dfsim --graph mapped.dot --mapped --orig-graph orig.dot \
  --random-inputs 5 --seed 99 --max-cycles 5000) > tmp/14_remove.txt 2>&1
sim_exit=$?
if [ "$sim_exit" -ne 0 ]; then
  FAIL=$((FAIL + 1)); echo "FAIL: 14 mapped DFG drains (exit $sim_exit)"
  cat tmp/14_remove.txt | sed 's/^/    /'
else
  PASS=$((PASS + 1)); echo "PASS: 14 mapped DFG drains (exit 0)"
  cp "$MD"/Node0x55b384226670.hex tmp/14_ax.hex
  cp "$MD"/Node0x5*288b0.hex tmp/14_ay.hex
  cp "$MD"/Node0x55b38422aaf0.hex tmp/14_az.hex
  python3 tests/12_nbody_dfg/reference.py "$MD/orig.dot" "$MD" > tmp/14_ref.txt 2>&1
  if diff -q tmp/14_ax.hex "$MD/Node0x55b384226670.hex" > /dev/null && \
     diff -q tmp/14_ay.hex "$MD"/Node0x5*288b0.hex > /dev/null && \
     diff -q tmp/14_az.hex "$MD/Node0x55b38422aaf0.hex" > /dev/null
  then
    PASS=$((PASS + 1)); echo "PASS: 14 mapped output matches independent reference interpreter"
  else
    FAIL=$((FAIL + 1)); echo "FAIL: 14 mapped output matches independent reference interpreter"
  fi
fi
remove_cycles=$(grep -oP 'cycles=\K\d+' tmp/14_remove.txt | head -1)

rm -f "$MD"/Node0x*.hex
(cd "$MD" && ../../dfsim --graph mapped.dot --mapped --orig-graph orig.dot --keep-wires \
  --random-inputs 5 --seed 99 --max-cycles 5000) > tmp/14_keep.txt 2>&1
rm -f "$MD"/Node0x*.hex
keep_cycles=$(grep -oP 'cycles=\K\d+' tmp/14_keep.txt | head -1)
if [ -n "$remove_cycles" ] && [ "$remove_cycles" = "$keep_cycles" ]; then
  PASS=$((PASS + 1)); echo "PASS: 14 --keep-wires drains in the identical cycle count ($remove_cycles) as default mode"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: 14 --keep-wires cycle count ($keep_cycles) != default mode ($remove_cycles)"
fi

echo "=== 13: --random-inputs CLI flag ==="
mkdir -p tmp
IN13=tmp/13_in0.hex
OUT13=tmp/13_out0.hex
expect_exit "13 generates and simulates in one pass" 0 \
  $DFSIM --graph tests/13_random_inputs/graph.dot --random-inputs 2000 --seed 123

if python3 - <<PYEOF
n = 0
bad = 0
with open("$IN13") as f:
    for line in f:
        line = line.strip()
        if not line:
            continue
        n += 1
        assert len(line) == 8 and all(c in "0123456789ABCDEFabcdef" for c in line), line
        v = int(line, 16)
        exponent = (v >> 23) & 0xFF
        if exponent == 0 or exponent == 0xFF:
            bad += 1
assert n == 2000, f"expected 2000 dataflits, got {n}"
assert bad == 0, f"{bad} subnormal/zero/inf/nan values generated"
PYEOF
then
  PASS=$((PASS + 1)); echo "PASS: 13 generated exactly 2000 valid non-subnormal dataflits"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 13 generated exactly 2000 valid non-subnormal dataflits"
fi

if diff -q "$IN13" "$OUT13" > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: 13 passthrough sink matches generated source exactly"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 13 passthrough sink matches generated source exactly"
fi

cp "$IN13" tmp/13_first.hex
$DFSIM --graph tests/13_random_inputs/graph.dot --random-inputs 2000 --seed 123 > /dev/null
if diff -q tmp/13_first.hex "$IN13" > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: 13 same --seed reproduces identical data"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 13 same --seed reproduces identical data"
fi

$DFSIM --graph tests/13_random_inputs/graph.dot --random-inputs 2000 > /dev/null
cp "$IN13" tmp/13_no_seed_a.hex
$DFSIM --graph tests/13_random_inputs/graph.dot --random-inputs 2000 > /dev/null
if ! diff -q tmp/13_no_seed_a.hex "$IN13" > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: 13 omitting --seed produces different data each run"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 13 omitting --seed produces different data each run"
fi

echo "=== 15: reconvergent-path imbalance ==="
expect_exit "15 drains" 0 $DFSIM --graph tests/15_reconvergence/graph.dot --stats-out tmp/stats15.csv
check_file "15 join result correct (5+5, both branches unmodified)" tests/15_reconvergence/out0.hex "0000000A"
recon_row=$(awk -F, '$1=="add0"' tmp/stats15.csv)
if echo "$recon_row" | grep -q ',fk0,0,3,,3$'; then
  PASS=$((PASS + 1))
  echo "PASS: 15 static imbalance matches hand-computed value (fork fk0, costs a=0/b=3, imbalance 3)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 15 static imbalance ($recon_row)"
fi
# Negative case, reusing test 04's fixture: add_b's two operands come from
# unrelated sources (one through fk0, the other a wholly separate input
# stream) -- no common fork, so recon_fork must be blank, not a wrong guess.
# (A fresh run, not tmp/stats04.csv -- that's only produced later in this
# script, by the "--stats: fork/ALU stall+starve counters" block below.)
$DFSIM --graph tests/04_fork_backpressure/graph.dot --stats-out tmp/stats15_negcase.csv > /dev/null
no_fork_row=$(awk -F, '$1=="add_b"' tmp/stats15_negcase.csv)
if echo "$no_fork_row" | grep -qE ',,,,,$'; then
  PASS=$((PASS + 1))
  echo "PASS: 15 correctly reports no common fork when operands share none (test 04's add_b)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 15 no-common-fork case ($no_fork_row)"
fi

# Partial-operand reconvergence on a ternary op (ffma's real x*x+c shape,
# a & b share a fork, c doesn't) -- the exact case that (a) an earlier
# version of this analysis silently missed entirely (required *all*
# operands to agree) and (b) a later stats.cpp bug null-dereferenced and
# crashed --stats on, since the plain full-arity case in graph.dot never
# exercises this code path at all. See graph_partial.dot's own comment.
expect_exit "15 partial reconvergence drains, no crash" 0 \
  $DFSIM --graph tests/15_reconvergence/graph_partial.dot --stats-out tmp/stats15_partial.csv
check_file "15 partial reconvergence result correct (3*3+1=10)" tests/15_reconvergence/pout0.hex "41200000"
partial_row=$(awk -F, '$1=="fma0"' tmp/stats15_partial.csv)
if echo "$partial_row" | grep -qE ',fk0,0,2,,2$'; then
  PASS=$((PASS + 1))
  echo "PASS: 15 partial reconvergence costs correct (fork fk0, a=0/b=2, port c excluded, imbalance 2)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 15 partial reconvergence costs ($partial_row)"
fi

# A resolved reconvergence whose branches happen to cost the same (imbalance
# 0) must say so explicitly, not silently filter into a dangling, empty
# "worst offenders" section (indistinguishable from "not working" -- this
# is exactly what a real mapped-netlist run surfaced).
bal_out=$($DFSIM --graph tests/15_reconvergence/graph_balanced.dot --stats --quiet)
check_file "15 balanced reconvergence result correct (7+7=E)" tests/15_reconvergence/bout0.hex "0000000E"
if echo "$bal_out" | grep -q "all 1 resolved join(s) are perfectly balanced"; then
  PASS=$((PASS + 1))
  echo "PASS: 15 balanced reconvergence (imbalance 0) is reported explicitly, not silently empty"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 15 balanced reconvergence reporting"
  echo "$bal_out" | sed -n '/Reconvergent/,/Pipelining/p' | sed 's/^/    /'
fi

echo "=== 16: parser gaps found consuming a real external DFG (blackscholes) ==="
expect_exit "16 drains (bare negative attribute value + ffms alias)" 0 \
  $DFSIM --graph tests/16_negative_and_ffms/graph.dot
check_file "16 result correct (2*3 - (-1) = 7)" tests/16_negative_and_ffms/out.hex "40E00000"

echo "=== --vcd export ==="
mkdir -p tmp
$DFSIM --graph tests/05_feedback/graph.dot --max-cycles 30 --vcd tmp/check.vcd > /dev/null 2>&1
if python3 - <<'PYEOF'
import re
text = open("tmp/check.vcd").read()
assert text.count("$enddefinitions") == 1
assert text.index("$enddefinitions") < text.index("#0")
decls = re.findall(r'\$var wire (\d+) (\S+) ', text)
sizes = {}
for size, vid in decls:
    assert vid not in sizes, "duplicate signal id"
    sizes[vid] = int(size)
assert text.count("$scope") == text.count("$upscope")
assert sizes  # at least clk + cycle were declared
for m in re.finditer(r'^b([01]+) (\S+)$', text, re.MULTILINE):
    bits, vid = m.group(1), m.group(2)
    assert vid in sizes, f"value change for undeclared id {vid}"
    assert len(bits) == sizes[vid], f"{vid}: expected {sizes[vid]} bits, got {len(bits)}"
assert re.search(r'\$var wire 1 (\S+) clk \$end', text), "no clk signal declared"
assert re.search(r'\$var wire 64 (\S+) cycle', text), "no 64-bit cycle counter declared"
PYEOF
then
  PASS=$((PASS + 1)); echo "PASS: vcd export is structurally well-formed"
else
  FAIL=$((FAIL + 1)); echo "FAIL: vcd export is structurally well-formed"
fi

if python3 - <<'PYEOF'
import re
text = open("tmp/check.vcd").read()
clk_id = re.search(r'\$var wire 1 (\S+) clk \$end', text).group(1)
cycle_id = re.search(r'\$var wire 64 (\S+) cycle', text).group(1)

state, snapshots, cur_time, pending = {}, [], None, False
for line in text.splitlines():
    line = line.strip()
    if line.startswith('#'):
        if pending:
            snapshots.append((cur_time, dict(state)))
        cur_time = int(line[1:])
        pending = True
        continue
    if line.startswith('b'):
        val, vid = line[1:].split(' ')
        state[vid] = int(val, 2)
    elif line and line[0] in '01':
        state[line[1:]] = int(line[0])
if pending:
    snapshots.append((cur_time, dict(state)))

rising = [(t, s[cycle_id]) for t, s in snapshots if s.get(clk_id) == 1]
assert len(rising) > 0, "no rising clk edges found"
for i, (t, c) in enumerate(rising):
    assert t == 2 * i, f"edge {i}: time={t}, expected {2*i}"
    assert c == i, f"edge {i}: cycle={c}, expected {i}"
PYEOF
then
  PASS=$((PASS + 1)); echo "PASS: vcd clk toggles and cycle counter tracks the actual cycle number"
else
  FAIL=$((FAIL + 1)); echo "FAIL: vcd clk toggles and cycle counter tracks the actual cycle number"
fi

echo "=== --stats: node counts + drain cycles (test 01) ==="
stats_out=$($DFSIM --graph tests/01_straight_pipe/graph.dot --stats)
sim_exit=$?
if [ "$sim_exit" -ne 0 ]; then
  FAIL=$((FAIL + 1)); echo "FAIL: stats-01 exit code (expected 0, got $sim_exit)"
else
  PASS=$((PASS + 1)); echo "PASS: stats-01 exit code unchanged (exit 0)"
fi
if echo "$stats_out" | grep -qE '^\s*input: 1$' && \
   echo "$stats_out" | grep -qE '^\s*buffer: 1$' && \
   echo "$stats_out" | grep -qE '^\s*output: 1$' && \
   echo "$stats_out" | grep -qE '^\s*TOTAL: 3$'
then
  PASS=$((PASS + 1)); echo "PASS: stats-01 node counts (1 input, 1 buffer, 1 output, 3 total)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: stats-01 node counts"
  echo "$stats_out" | sed 's/^/    /'
fi
if echo "$stats_out" | grep -qE 'Cycles to drain.*: 7$'; then
  PASS=$((PASS + 1)); echo "PASS: stats-01 drain-cycle count (7)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: stats-01 drain-cycle count"
  echo "$stats_out" | sed 's/^/    /'
fi

echo "=== --stats: fork/ALU stall+starve counters (test 04) ==="
stats_out=$($DFSIM --graph tests/04_fork_backpressure/graph.dot --stats --stats-out tmp/stats04.csv)
sim_exit=$?
if [ "$sim_exit" -ne 0 ]; then
  FAIL=$((FAIL + 1)); echo "FAIL: stats-04 exit code (expected 0, got $sim_exit)"
else
  PASS=$((PASS + 1)); echo "PASS: stats-04 exit code unchanged (exit 0)"
fi
# add_b's join genuinely starves on port b early on (see 04's own comment
# block), and fk0 genuinely waits on the slower sibling branch -- both
# already hand-verified elsewhere in this suite; --stats should surface
# them as non-zero counters.
add_starved=$(awk -F, '$1=="add_b" {print $7}' tmp/stats04.csv)   # starved_all column
fork_wait=$(awk -F, '$1=="fk0" {print $15}' tmp/stats04.csv)       # waiting_on_sibling column
if [ -n "$add_starved" ] && [ "$add_starved" != "0" ] && [ -n "$fork_wait" ] && [ "$fork_wait" != "0" ]; then
  PASS=$((PASS + 1)); echo "PASS: stats-04 add_b starved_all=$add_starved, fk0 waiting_on_sibling=$fork_wait (both non-zero)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: stats-04 stall/starve counters (add_b starved_all='$add_starved', fk0 waiting_on_sibling='$fork_wait')"
  cat tmp/stats04.csv | sed 's/^/    /'
fi

echo "=== --stats --stats-out: large real mapped graph (test 14, nbody_mapped) ==="
MD=tests/14_nbody_mapped
rm -f "$MD"/Node0x*.hex
(cd "$MD" && ../../dfsim --graph mapped.dot --mapped --orig-graph orig.dot \
  --random-inputs 5 --seed 99 --max-cycles 5000 --stats --stats-out ../../tmp/stats14.csv) \
  > tmp/stats14_run.txt 2>&1
sim_exit=$?
rm -f "$MD"/Node0x*.hex
if [ "$sim_exit" -ne 0 ]; then
  FAIL=$((FAIL + 1)); echo "FAIL: stats-14 exit code (expected 0, got $sim_exit)"
  cat tmp/stats14_run.txt | sed 's/^/    /'
else
  PASS=$((PASS + 1)); echo "PASS: stats-14 exit code unchanged (exit 0)"
fi
if [ -f tmp/stats14.csv ]; then
  header=$(head -1 tmp/stats14.csv)
  csv_rows=$(($(wc -l < tmp/stats14.csv) - 1))
  node_count=$(grep -oP 'TOTAL: \K\d+' tmp/stats14_run.txt | head -1)
  if echo "$header" | grep -q '^name,kind,op,depth,firing,backpressured,starved_all,starved_partial,busy,empty,full,partial,stalled,idle,waiting_on_sibling,exhausted,blocked_backpressure,flowing,consumed,idle_unused,straggler_a,straggler_b,straggler_c,mem_issued,outstanding_stall,mem_write,backend_stall,occupancy_min,occupancy_max,occupancy_avg,occupancy_samples,recon_fork,recon_cost_a,recon_cost_b,recon_cost_c,recon_imbalance$' \
     && [ -n "$node_count" ] && [ "$csv_rows" = "$node_count" ]
  then
    PASS=$((PASS + 1)); echo "PASS: stats-14 CSV header + row count matches node total ($csv_rows rows)"
  else
    FAIL=$((FAIL + 1))
    echo "FAIL: stats-14 CSV header/row count (rows=$csv_rows, node total=$node_count)"
    echo "    header: $header"
  fi
else
  FAIL=$((FAIL + 1)); echo "FAIL: stats-14 CSV file not written"
fi

echo "=== --fu-config: PE-variant-specific op set/latency (test 14, nbody_mapped) ==="
MD=tests/14_nbody_mapped
rm -f "$MD"/Node0x*.hex
(cd "$MD" && ../../dfsim --graph mapped.dot --mapped --orig-graph orig.dot \
  --random-inputs 5 --seed 99 --max-cycles 5000 --fu-config ../../configs/fu_cgra_full_8x32.txt) \
  > tmp/fu_full.txt 2>&1
sim_exit=$?
rm -f "$MD"/Node0x*.hex
full_cycles=$(grep -oP 'cycles=\K\d+' tmp/fu_full.txt | head -1)
default_cycles=$(grep -oP 'cycles=\K\d+' tmp/14_remove.txt | head -1)
if [ "$sim_exit" -eq 0 ] && [ -n "$full_cycles" ] && [ "$full_cycles" = "$default_cycles" ]; then
  PASS=$((PASS + 1))
  echo "PASS: fu-config matching-variant config reproduces the built-in default cycle count ($full_cycles)"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: fu-config matching-variant (exit=$sim_exit, got $full_cycles cycles, expected $default_cycles)"
  cat tmp/fu_full.txt | sed 's/^/    /'
fi

(cd "$MD" && ../../dfsim --graph mapped.dot --mapped --orig-graph orig.dot \
  --fu-config ../../configs/fu_cgra_8x32.txt) > tmp/fu_5op.txt 2>&1
sim_exit=$?
if [ "$sim_exit" -eq 1 ] && grep -q "not supported by the configured FU variant" tmp/fu_5op.txt; then
  PASS=$((PASS + 1))
  echo "PASS: fu-config rejects an op (sqrt) unsupported by a reduced-opcode PE variant (exit 1)"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: fu-config reduced-opcode rejection (exit=$sim_exit)"
  cat tmp/fu_5op.txt | sed 's/^/    /'
fi

echo "=== scripts/override_buffer_depth.py: per-role buffer depth override ==="
MD=tests/14_nbody_mapped
python3 scripts/override_buffer_depth.py "$MD/mapped.dot" tmp/mapped_override.dot \
  --set buffA=2 --set buffB=2 --set buffC=2 --set buffOut=8 > tmp/override_run.txt 2>&1
script_exit=$?
if [ "$script_exit" -eq 0 ]; then
  PASS=$((PASS + 1)); echo "PASS: override script runs (exit 0)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: override script exit $script_exit"
  cat tmp/override_run.txt | sed 's/^/    /'
fi

python3 scripts/override_buffer_depth.py tmp/mapped_override.dot tmp/mapped_override2.dot \
  --set buffA=2 --set buffB=2 --set buffC=2 --set buffOut=8 > /dev/null 2>&1
if diff -q tmp/mapped_override.dot tmp/mapped_override2.dot > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: override script is idempotent (re-running on its own output is a no-op)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: override script is not idempotent"
fi

rm -f "$MD"/Node0x*.hex
(cd "$MD" && ../../dfsim --graph ../../tmp/mapped_override.dot --mapped --orig-graph orig.dot \
  --random-inputs 5 --seed 99 --max-cycles 5000 --stats --stats-out ../../tmp/override_stats.csv) \
  > tmp/override_sim.txt 2>&1
sim_exit=$?
if [ "$sim_exit" -eq 0 ]; then
  PASS=$((PASS + 1)); echo "PASS: dfsim drains the depth-overridden netlist (exit 0)"
  cp "$MD"/Node0x55b384226670.hex tmp/override_ax.hex
  cp "$MD"/Node0x5*288b0.hex tmp/override_ay.hex
  cp "$MD"/Node0x55b38422aaf0.hex tmp/override_az.hex
  python3 tests/12_nbody_dfg/reference.py "$MD/orig.dot" "$MD" > tmp/override_ref.txt 2>&1
  if diff -q tmp/override_ax.hex "$MD/Node0x55b384226670.hex" > /dev/null && \
     diff -q tmp/override_ay.hex "$MD"/Node0x5*288b0.hex > /dev/null && \
     diff -q tmp/override_az.hex "$MD/Node0x55b38422aaf0.hex" > /dev/null
  then
    PASS=$((PASS + 1)); echo "PASS: depth override doesn't change computed values (bit-exact vs reference)"
  else
    FAIL=$((FAIL + 1)); echo "FAIL: depth override changed computed values vs reference"
  fi
else
  FAIL=$((FAIL + 1)); echo "FAIL: dfsim exit $sim_exit on depth-overridden netlist"
  cat tmp/override_sim.txt | sed 's/^/    /'
fi
rm -f "$MD"/Node0x*.hex

# buffA/buffB/buffC (76+52+32=160 nodes) at depth=2, buffOut (80 nodes) at
# depth=8 -- confirms the override reached the simulated BufferNodes, not
# just the text file (depth column, buffer rows only).
depth2_count=$(awk -F, '$2=="buffer" && $4=="2" {c++} END{print c+0}' tmp/override_stats.csv)
depth8_count=$(awk -F, '$2=="buffer" && $4=="8" {c++} END{print c+0}' tmp/override_stats.csv)
if [ "$depth2_count" = "160" ] && [ "$depth8_count" = "80" ]; then
  PASS=$((PASS + 1))
  echo "PASS: --stats-out shows the override applied (160 nodes at depth=2, 80 at depth=8)"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: --stats-out depth breakdown (depth=2: $depth2_count, expected 160; depth=8: $depth8_count, expected 80)"
fi

echo "=== scripts/stats_heatmap.py: raw DFG mode ==="
python3 scripts/stats_heatmap.py --graph tests/04_fork_backpressure/graph.dot --stats tmp/stats04.csv \
  --metric alu-starvation-pct -o tmp/heatmap_dfg --no-render > tmp/heatmap_dfg_run.txt 2>&1
script_exit=$?
if [ "$script_exit" -eq 0 ] && [ -f tmp/heatmap_dfg.dot ] && grep -q 'add_b.*fillcolor' tmp/heatmap_dfg.dot; then
  PASS=$((PASS + 1)); echo "PASS: heatmap script colors the raw DFG's ALU node (exit 0)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: heatmap script raw DFG mode (exit $script_exit)"
  cat tmp/heatmap_dfg_run.txt | sed 's/^/    /'
fi
# Every other node must still be present (structure preserved), just colored.
if grep -q '^  src_main ' tmp/heatmap_dfg.dot && grep -q '^  sink_b ' tmp/heatmap_dfg.dot; then
  PASS=$((PASS + 1)); echo "PASS: heatmap script preserves every node and the original edges"
else
  FAIL=$((FAIL + 1)); echo "FAIL: heatmap script dropped or renamed nodes"
fi

echo "=== scripts/stats_heatmap.py: CGRA mode ==="
python3 scripts/stats_heatmap.py --stats tmp/stats14.csv --metric alu-starvation-pct --role alu \
  -o tmp/heatmap_cgra --no-render > tmp/heatmap_cgra_run.txt 2>&1
script_exit=$?
if [ "$script_exit" -eq 0 ] && grep -q '8 rows x 16 cols' tmp/heatmap_cgra_run.txt \
   && grep -q 'pos=' tmp/heatmap_cgra.dot
then
  PASS=$((PASS + 1)); echo "PASS: heatmap script infers array size and renders a CGRA diagram (exit 0)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: heatmap script CGRA mode (exit $script_exit)"
  cat tmp/heatmap_cgra_run.txt | sed 's/^/    /'
fi

python3 scripts/stats_heatmap.py --graph tests/14_nbody_mapped/mapped.dot --stats tmp/stats14.csv \
  --metric alu-starvation-pct --role alu -o tmp/heatmap_cgra_edges --no-render > tmp/heatmap_edges_run.txt 2>&1
script_exit=$?
used_count=$(grep -oP ', \K\d+(?= used connection)' tmp/heatmap_edges_run.txt)
if [ "$script_exit" -eq 0 ] && [ -n "$used_count" ] && [ "$used_count" -gt 0 ] \
   && grep -q 'dir=forward' tmp/heatmap_cgra_edges.dot
then
  PASS=$((PASS + 1))
  echo "PASS: heatmap script draws real routed connections when --graph is given ($used_count edges)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: heatmap script --graph edge overlay (exit $script_exit)"
  cat tmp/heatmap_edges_run.txt | sed 's/^/    /'
fi

# A used (dir=forward, colored) pair must never also keep its gray
# (dir=none) structural placeholder -- every "A -> B;" gray line's pair
# must be absent from the colored edge set, in either direction.
if python3 - tmp/heatmap_cgra_edges.dot <<'PYEOF'
import re, sys
text = open(sys.argv[1]).read()
# The gray structural edges and the colored/used edges are each declared
# right after their own `edge [...]` default line, in that order -- split
# on it to look at each block's pairs separately.
sections = text.split('edge [')
assert len(sections) == 3, f"expected exactly 2 edge[...] blocks, found {len(sections)-1}"
gray_pairs = set(re.findall(r'(\w+) -> (\w+);', sections[1]))
used_pairs = set(re.findall(r'(\w+) -> (\w+)', sections[2]))
overlap = {(a, b) for (a, b) in gray_pairs if (a, b) in used_pairs or (b, a) in used_pairs}
sys.exit(1 if overlap else 0)
PYEOF
then
  PASS=$((PASS + 1))
  echo "PASS: heatmap script never draws a gray placeholder for a used connection"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: heatmap script drew a gray placeholder alongside a used connection"
fi

expect_exit "heatmap script requires --role in CGRA mode" 2 \
  python3 scripts/stats_heatmap.py --stats tmp/stats14.csv --metric alu-starvation-pct -o tmp/heatmap_x --no-render
expect_exit "heatmap script rejects --role in raw DFG mode" 2 \
  python3 scripts/stats_heatmap.py --graph tests/04_fork_backpressure/graph.dot --stats tmp/stats04.csv \
    --metric alu-starvation-pct --role alu -o tmp/heatmap_x --no-render

echo "=== scripts/mapping_visualizer.py ==="
python3 scripts/mapping_visualizer.py --graph tests/14_nbody_mapped/mapped.dot \
  --orig-graph tests/14_nbody_mapped/orig.dot -o tmp/mapping_nbody --no-render > tmp/mapping_nbody_run.txt 2>&1
script_exit=$?
labeled_count=$(grep -oP '\K\d+(?= PE\(s\) labeled)' tmp/mapping_nbody_run.txt)
if [ "$script_exit" -eq 0 ] && [ -n "$labeled_count" ] && [ "$labeled_count" -gt 0 ] \
   && grep -q 'dir=forward' tmp/mapping_nbody.dot
then
  PASS=$((PASS + 1))
  echo "PASS: mapping visualizer labels PEs with an operator and draws colored connections ($labeled_count PEs)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: mapping visualizer basic run (exit $script_exit)"
  cat tmp/mapping_nbody_run.txt | sed 's/^/    /'
fi

# Every labeled PE's opcode must be a real opcode string, not the '?'
# fallback -- i.e. every maps_to_op cross-reference into orig.dot resolved.
if grep -oP 'label="\d+,\d+\\n\K[a-z?]+' tmp/mapping_nbody.dot | sort -u | grep -qx '?'; then
  FAIL=$((FAIL + 1)); echo "FAIL: mapping visualizer left an unresolved '?' opcode label"
else
  PASS=$((PASS + 1)); echo "PASS: mapping visualizer resolved every PE's opcode via maps_to_op"
fi

# A used (colored) pair must never also keep its gray (dir=none) structural
# placeholder -- same invariant as the heatmap script's edge overlay.
if python3 - tmp/mapping_nbody.dot <<'PYEOF'
import re, sys
text = open(sys.argv[1]).read()
sections = text.split('edge [')
assert len(sections) == 2, f"expected exactly 1 edge[...] block (gray defaults), found {len(sections)-1}"
gray_pairs = set(re.findall(r'(\w+) -> (\w+);', sections[1]))
used_pairs = set(re.findall(r'(\w+) -> (\w+) \[color', text))
overlap = {(a, b) for (a, b) in gray_pairs if (a, b) in used_pairs or (b, a) in used_pairs}
sys.exit(1 if overlap else 0)
PYEOF
then
  PASS=$((PASS + 1))
  echo "PASS: mapping visualizer never draws a gray placeholder for a used connection"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: mapping visualizer drew a gray placeholder alongside a used connection"
fi

# A fork's fan-out branches must share their incoming datapath's color --
# i.e. this isn't just "one color per edge". Find any node with 2+ colored
# incoming... no: find any node with 2+ colored OUTGOING edges fed by a
# single colored incoming edge (a fork), and check they all match.
if python3 - tmp/mapping_nbody.dot <<'PYEOF'
import re, sys
from collections import defaultdict
text = open(sys.argv[1]).read()
edges = re.findall(r'(\w+) -> (\w+) \[color="(#[0-9a-f]+)"', text)
by_src = defaultdict(list)
in_color = defaultdict(set)
for a, b, c in edges:
    by_src[a].append((b, c))
    in_color[b].add(c)
# A node fed by exactly one color with 2+ outgoing edges: all outgoing
# edges of the SAME run must keep that color (a fork fan-out).
checked = 0
for node, outs in by_src.items():
    if len(in_color[node]) == 1 and len(outs) >= 2:
        (only_in,) = in_color[node]
        checked += 1
        if any(c != only_in for _, c in outs):
            sys.exit(1)
sys.exit(0 if checked > 0 else 2)  # 2: inconclusive, no fan-out found in this netlist
PYEOF
then
  PASS=$((PASS + 1))
  echo "PASS: mapping visualizer keeps a fork's fan-out branches the same color"
elif [ $? -eq 2 ]; then
  echo "SKIP: mapping visualizer fork-color check (no fan-out case found in this netlist)"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: mapping visualizer changed color across a fork's fan-out"
fi

echo "=== whitespace-tolerant mapped-netlist format (test 17) ==="
# Not every CGRA-ME config/version emits the same tight, unindented
# 'NAME[attrs];' / 'a"->"b;' style -- test 17's fixture uses 'NAME [attrs];'
# / 'a" -> "b;' throughout (as a real netlist supplied by the user did),
# which used to make every one of these regex-based scripts either error
# out or silently find zero edges.
python3 scripts/mapping_visualizer.py --graph tests/17_spaced_mapped_format/mapped.dot \
  --orig-graph tests/17_spaced_mapped_format/orig.dot -o tmp/mapping_spaced --no-render \
  > tmp/mapping_spaced_run.txt 2>&1
script_exit=$?
if [ "$script_exit" -eq 0 ] && grep -q '1 rows x 2 cols' tmp/mapping_spaced_run.txt \
   && [ "$(grep -oP 'label="1,0\\n\K[a-z?]+' tmp/mapping_spaced.dot)" = "fadd" ]
then
  PASS=$((PASS + 1)); echo "PASS: mapping visualizer tolerates CGRA-ME's spaced/indented netlist format"
else
  FAIL=$((FAIL + 1)); echo "FAIL: mapping visualizer choked on the spaced netlist format (exit $script_exit)"
  cat tmp/mapping_spaced_run.txt | sed 's/^/    /'
fi

# The multi-hop pe_0_0 -> pe_1_0 connection (2 underlying wires, same
# datapath color) must render as one valid edge with a count label -- a
# past bug nested the label's own brackets inside the edge's attribute
# list instead of adding it as another attribute, producing invalid
# Graphviz syntax whenever an edge's hop count exceeded 1.
if grep -qP '^  pe_0_0 -> pe_1_0 \[color="#[0-9a-f]+", dir=forward, arrowsize=0\.6, penwidth=1\.6, label="2"\];$' \
    tmp/mapping_spaced.dot
then
  PASS=$((PASS + 1)); echo "PASS: mapping visualizer's multi-hop edge label is valid Graphviz syntax"
else
  FAIL=$((FAIL + 1)); echo "FAIL: mapping visualizer's multi-hop edge label is malformed"
fi

python3 scripts/override_buffer_depth.py tests/17_spaced_mapped_format/mapped.dot \
  tmp/override_spaced.dot --set buffA=4 > tmp/override_spaced_run.txt 2>&1
script_exit=$?
if [ "$script_exit" -eq 0 ] && grep -q 'buffA.buffer0.*depth=4' tmp/override_spaced.dot; then
  PASS=$((PASS + 1)); echo "PASS: override_buffer_depth.py tolerates the spaced netlist format"
else
  FAIL=$((FAIL + 1)); echo "FAIL: override_buffer_depth.py choked on the spaced netlist format (exit $script_exit)"
  cat tmp/override_spaced_run.txt | sed 's/^/    /'
fi

if python3 - <<'PYEOF'
import sys
sys.path.insert(0, 'scripts')
import stats_heatmap
edges = stats_heatmap.compute_used_edges('tests/17_spaced_mapped_format/mapped.dot')
sys.exit(0 if edges.get(('pe_0_0', 'pe_1_0')) == 2 else 1)
PYEOF
then
  PASS=$((PASS + 1)); echo "PASS: stats_heatmap.py's edge parser tolerates the spaced netlist format"
else
  FAIL=$((FAIL + 1)); echo "FAIL: stats_heatmap.py's edge parser choked on the spaced netlist format"
fi

echo "=== scripts/mapping_visualizer.py: iteration node coloring (test 18) ==="
# Two independent "unrolled copies" whose ALUs are tagged with deliberately
# non-argN-like cgra_iteration values ("batch7", "tile-xyz") -- grouping
# must key off the tag's exact string, never an assumed "argN[+K]" naming
# pattern. Edges must still be colored by datapath (unaffected by this).
python3 scripts/mapping_visualizer.py --graph tests/18_iteration_coloring/mapped.dot \
  --orig-graph tests/18_iteration_coloring/orig.dot -o tmp/mapping_iter \
  --no-render > tmp/mapping_iter_run.txt 2>&1
script_exit=$?
if [ "$script_exit" -eq 0 ] && grep -q '2 PE(s) colored by iteration (2 distinct value(s))' tmp/mapping_iter_run.txt
then
  PASS=$((PASS + 1)); echo "PASS: mapping visualizer finds 2 distinct iteration values"
else
  FAIL=$((FAIL + 1)); echo "FAIL: mapping visualizer iteration node coloring (exit $script_exit)"
  cat tmp/mapping_iter_run.txt | sed 's/^/    /'
fi

if python3 - tmp/mapping_iter.dot <<'PYEOF'
import re, sys
text = open(sys.argv[1]).read()
fill = dict(re.findall(r'(pe_\d+_\d+) \[.*?fillcolor="(#[0-9a-f]+)"', text))
edge_colors = set(re.findall(r'\w+ -> \w+ \[color="(#[0-9a-f]+)"', text))
DEFAULT_OP_FILL = '#ffe9a8'
assert fill['pe_0_0'] != DEFAULT_OP_FILL, "PE with a tagged ALU kept the flat default fill"
assert fill['pe_1_0'] != DEFAULT_OP_FILL, "PE with a tagged ALU kept the flat default fill"
assert fill['pe_0_0'] != fill['pe_1_0'], \
    f"the two independent iterations were colored the same: {fill['pe_0_0']}"
# Node fill colors and edge (datapath) colors are two independent palettes
# -- a PE's fill must never just be copying whatever color its own edges got.
assert not (edge_colors & set(fill.values())), \
    "node fill colors overlapped with the separate datapath edge palette"
PYEOF
then
  PASS=$((PASS + 1))
  echo "PASS: mapping visualizer colors each PE by its own ALU's iteration tag"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: mapping visualizer's iteration node coloring is wrong"
fi

if python3 scripts/stats_heatmap.py --list-metrics | grep -q 'alu-starvation-pct'; then
  PASS=$((PASS + 1)); echo "PASS: heatmap script --list-metrics lists curated metrics"
else
  FAIL=$((FAIL + 1)); echo "FAIL: heatmap script --list-metrics"
fi

echo "=== 19: memory-mapped load ==="
expect_exit "19 drains" 0 $DFSIM --graph tests/19_mem_load/graph.dot \
  --io-config tests/19_mem_load/io_config.txt --mem-init default=tests/19_mem_load/mem_init.txt
check_file "19 sink receives memory contents in address order" tests/19_mem_load/out0.hex \
"00000001
00000002
00000003
00000004
00000005
00000006
00000007
00000008"

echo "=== 20: memory-mapped store ==="
expect_exit "20 drains" 0 $DFSIM --graph tests/20_mem_store/graph.dot \
  --io-config tests/20_mem_store/io_config.txt --mem-dump default=tmp/20_dump.txt
if diff -q tests/20_mem_store/expected_dump.txt tmp/20_dump.txt > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: 20 dumped memory matches expected addr:data pairs exactly"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 20 dumped memory matches expected addr:data pairs exactly"
  diff tests/20_mem_store/expected_dump.txt tmp/20_dump.txt | sed 's/^/    /'
fi

echo "=== 21: memory-mapped nodes sharing one region (cross-tile read-after-write) ==="
expect_exit "21 drains" 0 $DFSIM --graph tests/21_mem_shared_region/graph.dot \
  --io-config tests/21_mem_shared_region/io_config.txt
check_file "21 load sees exactly what the store wrote (shared 'default' region)" \
  tests/21_mem_shared_region/out0.hex \
"0000002A
0000002B
0000002C
0000002D"

echo "=== 25: cache directives rejected at load time ==="
for bad in unknown_cache region_mismatch fixed_region link_latency; do
  expect_exit "25 bad_$bad rejected" 1 $DFSIM --graph tests/25_mem_caches/graph.dot \
    --io-config tests/25_mem_caches/bad_$bad.txt
done

echo "=== 26: program mode (DMA into a scratchpad, two accumulating launches, DMA out) ==="
expect_exit "26 program completes" 0 $DFSIM --program tests/26_program/program.txt \
  --system tests/26_program/system.txt --mem-init D=tests/26_program/init.txt --mem-dump D=tmp/26_D.txt \
  --program-out tmp/26_timeline.csv
if grep '^00001' tmp/26_D.txt | diff -q - tests/26_program/expected_out.txt > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: 26 copied-out sums are exactly twice the input (two accumulating launches)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 26 sums differ"; grep '^00001' tmp/26_D.txt | sed 's/^/    /'
fi
if [ "$(sed -n 's/^r0,run,[0-9]*,\([0-9]*\),.*/\1/p' tmp/26_timeline.csv)" = "10" ] &&
   [ "$(sed -n 's/^r1,run,\([0-9]*\),.*/\1/p' tmp/26_timeline.csv)" = "$(sed -n 's/^r0,run,[0-9]*,[0-9]*,\([0-9]*\),.*/\1/p' tmp/26_timeline.csv)" ]; then
  PASS=$((PASS + 1)); echo "PASS: 26 r0's 10-cycle setup overlaps its DMA (starts at 10); r1's setup begins when r0 ends"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 26 timeline"; sed 's/^/    /' tmp/26_timeline.csv
fi
expect_exit "26 after= naming a later command rejected" 1 $DFSIM --program tests/26_program/bad_after.txt \
  --system tests/26_program/system.txt
expect_exit "26 region directive in a run's io file rejected" 1 $DFSIM --program tests/26_program/bad_io_program.txt \
  --system tests/26_program/system.txt

echo "=== 22: intermittent data rate (seeded random) ==="
expect_exit "22 drains despite withheld cycles" 0 $DFSIM --graph tests/22_intermittent_random/graph.dot \
  --io-config tests/22_intermittent_random/io_config.txt
check_file "22 sink contents unaffected by intermittent withholding" tests/22_intermittent_random/out0.hex \
"00000001
00000002
00000003
00000004
00000005
00000006
00000007
00000008
00000009
0000000A"
$DFSIM --graph tests/22_intermittent_random/graph.dot --io-config tests/22_intermittent_random/io_config.txt \
  --trace tmp/22_trace_a.csv > /dev/null
$DFSIM --graph tests/22_intermittent_random/graph.dot --io-config tests/22_intermittent_random/io_config.txt \
  --trace tmp/22_trace_b.csv > /dev/null
if diff -q tmp/22_trace_a.csv tmp/22_trace_b.csv > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: 22 same seed reproduces a byte-identical trace"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 22 same seed reproduces a byte-identical trace"
fi
sed 's/seed=123/seed=999/' tests/22_intermittent_random/io_config.txt > tmp/22_io_config_diffseed.txt
$DFSIM --graph tests/22_intermittent_random/graph.dot --io-config tmp/22_io_config_diffseed.txt \
  --trace tmp/22_trace_c.csv > /dev/null
if ! diff -q tmp/22_trace_a.csv tmp/22_trace_c.csv > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: 22 a different seed changes the trace"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 22 a different seed changes the trace"
fi

echo "=== 23: intermittent data rate (deterministic duty cycle) ==="
expect_exit "23 drains" 0 $DFSIM --graph tests/23_intermittent_duty/graph.dot \
  --io-config tests/23_intermittent_duty/io_config.txt
check_file "23 sink contents unaffected by duty-cycle gating" tests/23_intermittent_duty/out0.hex \
"00000001
00000002
00000003
00000004
00000005"
duty_out=$($DFSIM --graph tests/23_intermittent_duty/graph.dot --io-config tests/23_intermittent_duty/io_config.txt)
if echo "$duty_out" | grep -q 'cycles=17'; then
  PASS=$((PASS + 1)); echo "PASS: 23 duty-cycle gating produces the exact deterministic drain count (17 cycles)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 23 duty-cycle drain count (expected cycles=17)"
  echo "$duty_out" | sed 's/^/    /'
fi

# Mapped netlists turn io nodes into mem ports purely via --io-config, a
# path tests 19-21 (raw DFGs) never reach: a mapped mem=store node used to
# be wired as if it were a SinkNode, leaving its input null (segfault on
# cycle 0). One input and one output of the real nbody netlist go through
# memory here, the rest stay file-based; the stored array must equal the
# plain run's sink output.
echo "=== 14m: --mapped with --io-config mem=load/mem=store ports ==="
MD=tests/14_nbody_mapped
LD=Node0x55b384193740
ST=Node0x55b384226670
rm -rf tmp/14m && mkdir -p tmp/14m/file tmp/14m/mem
(cd tmp/14m/file && ../../../dfsim --graph ../../../$MD/mapped.dot --mapped \
  --orig-graph ../../../$MD/orig.dot --random-inputs 5 --seed 99 --max-cycles 5000) \
  > tmp/14m/file.txt 2>&1
cp tmp/14m/file/Node0x*.hex tmp/14m/mem/
rm -f tmp/14m/mem/$ST.hex
awk '{ printf "%08X:%s\n", 4096 + 4 * (NR - 1), $1 }' tmp/14m/file/$LD.hex > tmp/14m/init.txt
printf '%s mem=load dimx=5 incx=1 ldx=1 startx=0 base=0x1000 latency=1\n%s mem=store dimx=5 incx=1 ldx=1 startx=0 base=0x2000\n' \
  $LD $ST > tmp/14m/io_config.txt
(cd tmp/14m/mem && ../../../dfsim --graph ../../../$MD/mapped.dot --mapped \
  --orig-graph ../../../$MD/orig.dot --io-config ../io_config.txt --mem-init default=../init.txt \
  --mem-dump default=../dump.txt --max-cycles 5000) > tmp/14m/mem.txt 2>&1
mem_exit=$?
awk '{ printf "%08X:%s\n", 8192 + 4 * (NR - 1), $1 }' tmp/14m/file/$ST.hex > tmp/14m/expected.txt
if [ "$mem_exit" -eq 0 ] && grep -i '^00002' tmp/14m/dump.txt | diff -qi - tmp/14m/expected.txt > /dev/null; then
  PASS=$((PASS + 1)); echo "PASS: 14m mapped mem=store writes exactly the plain run's sink output"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 14m mapped mem=load/mem=store (exit $mem_exit)"
  sed 's/^/    /' tmp/14m/mem.txt
fi

echo "=== 27: --primitives presets and per-node impl= ==="
expect_drain() {  # name, expected cycles, dfsim args...
  local name="$1" want="$2"; shift 2
  local out
  out=$("$@" 2>&1)
  if echo "$out" | grep -q "cycles=$want\$"; then
    PASS=$((PASS + 1)); echo "PASS: $name ($want cycles)"
  else
    FAIL=$((FAIL + 1)); echo "FAIL: $name: expected cycles=$want"; echo "$out" | sed 's/^/    /'
  fi
}
T27=tests/27_primitives
expect_drain "27 default preset: full rate through depth-1 buffers" 23 $DFSIM --graph $T27/graph.dot
expect_drain "27 cgrame-riken-batch (stop_when_full): depth-1 buffers at half rate" 42 $DFSIM --graph $T27/graph.dot --primitives cgrame-riken-batch
expect_drain "27 chigra (stop_when_full): depth-1 buffers at half rate" 42 $DFSIM --graph $T27/graph.dot --primitives chigra
expect_drain "27 impl=stop_when_full on one node" 42 $DFSIM --graph $T27/graph_impl.dot
check_file "27 sink contents unchanged by the preset" tmp/27_out0.hex "$(cat $T27/in0.hex)"
printf 'base chigra\nbuffer accept_on_dequeue\n' > tmp/27_preset.txt
expect_drain "27 preset file overriding one role" 23 $DFSIM --graph $T27/graph.dot --primitives tmp/27_preset.txt
expect_exit "27 unknown impl= value rejected" 1 $DFSIM --graph $T27/graph_bad_impl.dot
expect_exit "27 unknown preset rejected" 1 $DFSIM --graph $T27/graph.dot --primitives no-such-preset

echo "=== 28: vanilla CGRA-ME (upstream elastic_RIKEN) mapped netlist ==="
# Upstream calls the FP cell `fpunit` (RIKEN_Batch: `fpunit_Riken`); it must
# load as an FU under every preset and compute a*c + b*1.0 exactly.
T28=tests/28_cgrame_vanilla_mapped
for p in dfsim cgrame-riken-batch cgrame-vanilla chigra; do
  rm -rf tmp/28 && mkdir -p tmp/28 && cp $T28/l0_n2.hex $T28/l0_n4.hex tmp/28/
  (cd tmp/28 && ../../dfsim --graph ../../$T28/mapped.dot --mapped --orig-graph ../../$T28/orig.dot \
     --primitives $p --max-cycles 5000) > tmp/28_$p.txt 2>&1
  if [ $? -eq 0 ] && diff -qi tmp/28/l0_n5.hex $T28/expected_l0_n5.hex > /dev/null; then
    PASS=$((PASS + 1)); echo "PASS: 28 vanilla netlist under $p drains with correct output"
  else
    FAIL=$((FAIL + 1)); echo "FAIL: 28 vanilla netlist under $p"; sed 's/^/    /' tmp/28_$p.txt
  fi
done
sed 's/FPALU\.fpunit"/FPALU.fpunitX"/g' $T28/mapped.dot > tmp/28_unknown_cell.dot
expect_exit "28 unknown cell carrying an op rejected (not elided as a wire)" 1 \
  $DFSIM --graph tmp/28_unknown_cell.dot --mapped --orig-graph $T28/orig.dot

printf '0:io_right_5.IOPin.io rate=duty active=1 period=2\n' > tmp/28/io_pin.txt
out=$(cd tmp/28 && ../../dfsim --graph ../../$T28/mapped.dot --mapped --orig-graph ../../$T28/orig.dot \
  --io-config io_pin.txt 2>&1)
if echo "$out" | grep -q "warning: --io-config entry '0:io_right_5.IOPin.io' matches no"; then
  PASS=$((PASS + 1)); echo "PASS: 28 --io-config entry naming a mapped pin (not the DFG id) is reported"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 28 unmatched --io-config entry not reported"; echo "$out" | sed 's/^/    /'
fi

echo "=== 29: const-fed buffer does not block the drain ==="
printf '00000001\n00000002\n00000005\n' > tmp/29_in.hex
expect_exit "29 const -> buffer graph drains" 0 $DFSIM --graph tests/29_const_fed_drain/graph.dot --max-cycles 200
check_file "29 output is input + 3" tmp/29_out.hex "$(printf '00000004\n00000005\n00000008')"

echo "=== 30: own-dialect reg role ==="
# A buffer node with role=reg uses the preset's reg implementation; any other
# role is a load error.
printf 'digraph g {\n  i [opcode=input, file="tmp/30_in.hex"];\n  r [opcode=buffer, role=reg];\n  o [opcode=output, file="tmp/30_out.hex"];\n  i -> r; r -> o;\n}\n' > tmp/30_reg.dot
printf '00000001\n00000002\n' > tmp/30_in.hex
expect_exit "30 role=reg buffer loads" 0 $DFSIM --graph tmp/30_reg.dot
sed 's/role=reg/role=latch/' tmp/30_reg.dot > tmp/30_bad_role.dot
expect_exit "30 unknown buffer role rejected" 1 $DFSIM --graph tmp/30_bad_role.dot

echo "=== Primitive calibrations (dfsim presets vs recorded RTL traces, calibration/) ==="
for fabric in cgrame-vanilla cgrame-riken-batch cgrame-vanilla-fabric; do
  if make -s -C calibration/$fabric check; then
    PASS=$((PASS + 1))
  else
    FAIL=$((FAIL + 1)); echo "FAIL: $fabric calibration (calibration/README.md)"
  fi
done

echo
echo "$PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
