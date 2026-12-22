#!/usr/bin/env bash
# Usage: bash tools/agent/ab_bench.sh [A=./dynajs.base] [B=./dynajs] [ROUNDS=3]
# Runs the four bench/nursery kernels ROUNDS times on both binaries, logs to bench/nursery/logs/NAME.A|.B, prints the A/B ratio of the median best time and whether the checksums match.
# Exit 0 ok, 1 checksum missing or mismatched, 2 a binary or kernel missing.
cd "$(dirname "$0")/../.." || exit 2
AWK=$(command -v gawk || echo awk)
A="${1:-./dynajs.base}"
B="${2:-./dynajs}"
R="${3:-3}"
[ -x "$A" ] || { echo "FAIL: $A missing or not executable"; exit 2; }
[ -x "$B" ] || { echo "FAIL: $B missing or not executable"; exit 2; }
KERNELS="bench/nursery/churn_vecmat.js bench/nursery/bench_ee.js bench/nursery/bench_json_records.js bench/nursery/controls.js"
missing=""
for k in $KERNELS; do
  [ -f "$k" ] || missing="$missing $k"
done
if [ -n "$missing" ]; then
  echo "FAIL: bench kernels missing (bench/* is not committed; they live in this tree only):"
  for k in $missing; do echo "  $k"; done
  exit 2
fi
mkdir -p bench/nursery/logs
for k in $KERNELS; do
  name=$(basename "$k" .js)
  for side in A B; do
    bin=$([ $side = A ] && echo "$A" || echo "$B")
    : > "bench/nursery/logs/$name.$side"
  done
  for rep in $(seq 1 "$R"); do
    for side in A B; do
      bin=$([ $side = A ] && echo "$A" || echo "$B")
      out=$(tools/bounded-run.sh 300 300 ab-bench -- "$bin" "$k" 2>&1)
      rc=$?
      echo "$out" >> "bench/nursery/logs/$name.$side"
      echo "rep$rep rc=$rc" >> "bench/nursery/logs/$name.$side"
      sleep 0.1
    done
  done
done
echo "=== per-kernel results (median of $R reps; A=$(basename "$A") off, B=$(basename "$B") on) ==="
rc_total=0
for k in $KERNELS; do
  name=$(basename "$k" .js)
  a=$(grep " best " "bench/nursery/logs/$name.A" | sed 's/.*best \([0-9.]*\) ms.*/\1/' | sort -n | sed -n 2p)
  b=$(grep " best " "bench/nursery/logs/$name.B" | sed 's/.*best \([0-9.]*\) ms.*/\1/' | sort -n | sed -n 2p)
  ca=$(grep -E "checksum|sink" "bench/nursery/logs/$name.A" | tr '\n' ';')
  cb=$(grep -E "checksum|sink" "bench/nursery/logs/$name.B" | tr '\n' ';')
  match="MISMATCH"
  if [ "$ca" = "$cb" ]; then
    match="checksum-ok"
  fi
  if [ -z "$ca" ] || [ -z "$cb" ]; then
    match="FAIL-no-checksum-captured"
    rc_total=1
  elif [ "$ca" != "$cb" ]; then
    rc_total=1
  fi
  if [ -n "$a" ] && [ -n "$b" ]; then
    ratio=$($AWK -v a="$a" -v b="$b" 'BEGIN { n = "^([0-9]+[.]?[0-9]*|[.][0-9]+)$"; if (a !~ n || b !~ n || b + 0 == 0) exit 1; printf "%.2fx", a / b }' 2>/dev/null || echo "n/a")
  else
    ratio="n/a"
    echo "note: $name produced no parsable timing lines"
  fi
  printf "%-18s A=%-9s B=%-9s %s  %s\n" "$name" "$a" "$b" "$ratio" "$match"
  if [ "$name" = "controls" ]; then
    paste <(grep -E "^i_" "bench/nursery/logs/$name.A") <(grep -E "^i_" "bench/nursery/logs/$name.B") | awk '{printf "    %-22s %s vs %s\n", $1, $2, $5}'
  fi
done
exit $rc_total
