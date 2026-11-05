#!/bin/bash
# Run the latency program at several delay settings and print one RESULT
# line per setting. Each line is sim time, charged time, instructions
# retired, average ns/instruction, the cost of one loop, and the retire
# count of each class. A non-zero status from latency_tb stops the script.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
tb="$root/test/latency_tb"
time_ns=1000000

run() {
  local name=$1
  shift
  echo
  echo "---- ${name} ----"
  # INST ALU LOAD STORE MUL DIV FP BRANCH CSR ATOMIC
  "$tb" "$name" "$time_ns" "$@"
}

run default        1  0  0  0  0  0  0  0  0  0
run all_5ns        5  0  0  0  0  0  0  0  0  0
run all_10ns      10  0  0  0  0  0  0  0  0  0
run slow_div       1  0  0  0  0 40  0  0  0  0
run slow_mem       1  0 10 10  0  0  0  0  0  0
run slow_fp        1  0  0  0  0  0 30  0  0  0
run alu4_branch2   1  4  0  0  0  0  0  2  0  0

echo
echo "Each RESULT line is one simulated millisecond of the same loop."
echo "loop_ns is the configured cost of one pass. ns_per_inst is charged time divided by instructions retired."
