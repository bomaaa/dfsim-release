#!/usr/bin/env bash
# Ramulator2-backed memory timing model test suite. NOT part of `make
# test` -- only run via `make WITH_RAMULATOR=1 test-ramulator`, which
# already built ./dfsim WITH_RAMULATOR=1 before invoking this script.
# Run from the repo root (relative paths below assume that).
set -u
cd "$(dirname "$0")/.."

DFSIM=./dfsim
PASS=0
FAIL=0
mkdir -p tmp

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

echo "=== RamulatorTimingModel isolated unit test (basic round trip, posted writes, real backpressure) ==="
g++ -std=c++17 -Wall -Wextra -O0 -g -Ithirdparty/ramulator2/src -o tests/ramulator_timing_model_test \
  tests/ramulator_timing_model_test.cpp build/ramulator/ramulator_timing_model.o build/ramulator/ramulator_power_plugin.o \
  -Lthirdparty/ramulator2 -lramulator -Wl,-rpath,"$(pwd)/thirdparty/ramulator2"
if ./tests/ramulator_timing_model_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: RamulatorTimingModel unit test"
fi

echo "=== DfsimPower plugin unit test (DRAM power counters: ACT/PRE/RD/WR/REF, active/idle cycles) ==="
g++ -std=c++17 -Wall -Wextra -O0 -g -Ithirdparty/ramulator2/src -o tests/ramulator_power_test \
  tests/ramulator_power_test.cpp build/ramulator/ramulator_timing_model.o build/ramulator/ramulator_power_plugin.o \
  -Lthirdparty/ramulator2 -lramulator -Wl,-rpath,"$(pwd)/thirdparty/ramulator2"
if ./tests/ramulator_power_test; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1)); echo "FAIL: DfsimPower unit test"
fi

echo "=== 24: end-to-end, real DRAM timing variability (row-hit vs row-conflict) ==="
expect_exit "24 row-hit pattern drains" 0 $DFSIM --graph tests/24_mem_ramulator_timing/graph.dot \
  --io-config tests/24_mem_ramulator_timing/io_config_rowhit.txt --stats-out tmp/24_rowhit.csv
rowhit_cycles=$($DFSIM --graph tests/24_mem_ramulator_timing/graph.dot \
  --io-config tests/24_mem_ramulator_timing/io_config_rowhit.txt --quiet | grep -oP 'cycles=\K\d+')

expect_exit "24 row-conflict pattern drains" 0 $DFSIM --graph tests/24_mem_ramulator_timing/graph.dot \
  --io-config tests/24_mem_ramulator_timing/io_config_rowconflict.txt --stats-out tmp/24_rowconflict.csv
rowconflict_cycles=$($DFSIM --graph tests/24_mem_ramulator_timing/graph.dot \
  --io-config tests/24_mem_ramulator_timing/io_config_rowconflict.txt --quiet | grep -oP 'cycles=\K\d+')

if [ -n "$rowhit_cycles" ] && [ -n "$rowconflict_cycles" ] && [ "$rowconflict_cycles" -gt "$rowhit_cycles" ]; then
  PASS=$((PASS + 1))
  echo "PASS: 24 row-conflict pattern (same address count, max_outstanding=1) takes strictly" \
       "more cycles than row-hit ($rowconflict_cycles > $rowhit_cycles) -- real DRAM timing" \
       "variability is genuinely visible end-to-end"
else
  FAIL=$((FAIL + 1))
  echo "FAIL: 24 expected rowconflict_cycles > rowhit_cycles, got rowhit=$rowhit_cycles" \
       "rowconflict=$rowconflict_cycles"
fi

echo "=== 25: caches sharing one region through the link arbiter ==="
cycles25=()
for c in near far; do
  expect_exit "25 $c drains" 0 $DFSIM --graph tests/25_mem_caches/graph.dot \
    --io-config tests/25_mem_caches/io_config_$c.txt --mem-init R0=tests/25_mem_caches/init.txt \
    --mem-dump R0=tmp/25_dump_$c.txt
  if diff -q tests/25_mem_caches/expected_out0.hex tmp/25_out0.hex > /dev/null &&
     diff -q tests/25_mem_caches/expected_out1.hex tmp/25_out1.hex > /dev/null &&
     [ "$(grep -c '^00004' tmp/25_dump_$c.txt)" -eq 16 ]; then
    PASS=$((PASS + 1)); echo "PASS: 25 $c loads read their arrays, the store landed"
  else
    FAIL=$((FAIL + 1)); echo "FAIL: 25 $c outputs or dump differ"
  fi
  out=$($DFSIM --graph tests/25_mem_caches/graph.dot --io-config tests/25_mem_caches/io_config_$c.txt \
    --mem-init R0=tests/25_mem_caches/init.txt --stats --quiet)
  cycles25+=("$(echo "$out" | grep -oP 'cycles=\K\d+' | head -1)")
  if echo "$out" | grep -q '^Memory region R0: link .*dram transactions: 6 read, 16 write' &&
     echo "$out" | grep -q '^Memory cache c0 (region R0): line coalescing (64 B): 32 reads -> 4 line reads' &&
     echo "$out" | grep -q '^Memory cache c1 (region R0): line coalescing (64 B): 32 reads -> 2 line reads'; then
    PASS=$((PASS + 1)); echo "PASS: 25 $c backend sees exactly the caches' line reads, reported once"
  else
    FAIL=$((FAIL + 1)); echo "FAIL: 25 $c stats lines"; echo "$out" | grep '^Memory' | sed 's/^/    /'
  fi
done
if [ -n "${cycles25[0]}" ] && [ -n "${cycles25[1]}" ] && [ "${cycles25[1]}" -gt "${cycles25[0]}" ]; then
  PASS=$((PASS + 1)); echo "PASS: 25 a 60-cycle link is slower (${cycles25[1]} > ${cycles25[0]} cycles)"
else
  FAIL=$((FAIL + 1)); echo "FAIL: 25 expected far > near, got ${cycles25[*]}"
fi

echo
echo "$PASS passed, $FAIL failed"
if [ "$FAIL" -ne 0 ]; then exit 1; fi
