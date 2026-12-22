#!/usr/bin/env dash
# tests/ctest/sweep-shards.sh BIN TEST_SOURCE OBJ... -- run one engine sweep binary as ISWEEP_SHARDS shards (default NCPU).
# Shard K writes OUT.shardK.out, overwritten each run (OUT = CTEST_CASE_DIR/<bin> when keyed, so runs with their own log
# dir do not share it, else BIN); the outputs are printed in shard order when all have exited.
# run.sh passes CTEST_CASE_KEY (the target's key) and CTEST_CASE_DIR: then each finished case is ledgered in
# CTEST_CASE_DIR/<bin>.tsv (format and rules: tests/lib/dyn-isweep.h) and a rerun skips the cases that passed on the same
# base key = target key + hash of TEST_SOURCE, the sweep headers, flags.env, the linked OBJs, the compiler version and the
# ISWEEP_*/OOM_*/sanitizer/DYNA* environment. Without them, or when an input is newer than BIN, nothing is skipped.
# Keyed, exit 0 needs every shard to report and every case to have a PASS from this run or the ledger. A shard that
# proved all its cases and still exited nonzero (a failure no case owns) appends a DROP row: every earlier PASS is void.
# Lines starting SKIP mark a partial run (CTEST_CASE_CALLER = limits the caller set, or partial cases): run.sh stores
# PART, never a cached PASS.
set -u
[ $# -ge 2 ] || { echo "usage: sweep-shards.sh BIN TEST_SOURCE OBJ..." >&2; exit 2; }
bin=$1 src=$2
shift 2
n=${ISWEEP_SHARDS:-${NCPU:-4}}
case $n in
  ''|*[!0-9]*|0*) echo "FAIL: sweep-shards: ISWEEP_SHARDS must be a positive integer (got '$n')"; exit 1 ;;
esac
base="" ledger="" out=$bin
awk=$(command -v gawk || command -v awk)
if [ -n "${CTEST_CASE_KEY:-}" ] && [ -n "${CTEST_CASE_DIR:-}" ] && mkdir -p "$CTEST_CASE_DIR"; then out=$CTEST_CASE_DIR/${bin##*/}; fi
if [ -n "${CTEST_CASE_KEY:-}" ] && [ -n "${CTEST_CASE_DIR:-}" ]; then
  flags=${ENG_OBJ:-.obj/release}/flags.env
  newer=$(find "$src" tests/lib/dyn-isweep.h tests/lib/dyn-oomrt.h "$flags" "$@" -newer "$bin" -print) || newer="(cannot check)"
  if [ -n "$newer" ]; then
    echo "sweep-cases: not keyed, inputs are newer than $bin: $(printf '%s\n' "$newer" | head -3 | tr '\n' ' ')"
  elif inputs=$(shasum "$src" tests/lib/dyn-isweep.h tests/lib/dyn-oomrt.h "$flags" "$@" &&
      ${ENG_CC:-cc} --version &&
      "$awk" 'BEGIN { for (k in ENVIRON) if (k ~ /^(CC|CF|CFLAGS|LDFLAGS|OPENSSL[A-Z_]*|SOURCE_DATE_EPOCH|ISWEEP_[A-Z_]+|OOM_[A-Z_]+|(ASAN|UBSAN|LSAN|TSAN)_OPTIONS|POOL_[A-Z_]+|DYNA?_[A-Z0-9_]+|DYNAJS_[A-Z0-9_]+)$/ && k !~ /^(DYNA_LOG|DYNA?_TEST_[A-Z0-9_]+|ISWEEP_SHARDS?)$/) print "env " k "=" ENVIRON[k] }' | LC_ALL=C sort) &&
      mkdir -p "$CTEST_CASE_DIR"; then
    base="$CTEST_CASE_KEY|$(printf '%s\n' "$inputs" | shasum | cut -c1-16)"
    ledger=$CTEST_CASE_DIR/${bin##*/}.tsv
  else
    echo "sweep-cases: not keyed, cannot hash the inputs of $bin"
  fi
fi
unset CTEST_CASE_KEY CTEST_CASE_LEDGER
pids=""
trap 'kill $pids 2>/dev/null; exit 130' INT TERM HUP
k=0
while [ "$k" -lt "$n" ]; do
  if [ -n "$base" ]; then
    CTEST_CASE_KEY=$base CTEST_CASE_LEDGER=$ledger ISWEEP_SHARD="$k/$n" ./tools/test-slot.sh -- "$bin" > "$out.shard$k.out" 2>&1 &
  else
    ISWEEP_SHARD="$k/$n" ./tools/test-slot.sh -- "$bin" > "$out.shard$k.out" 2>&1 &
  fi
  pids="$pids $!"
  k=$((k + 1))
done
rc=0 sts=""
for p in $pids; do
  wait "$p"
  st=$?
  [ "$st" = 0 ] || rc=1
  sts="$sts $st"
done
set --
k=0
while [ "$k" -lt "$n" ]; do
  cat "$out.shard$k.out" || rc=1
  set -- "$@" "$out.shard$k.out"
  k=$((k + 1))
done
if [ -n "$base" ]; then
  "$awk" -v n="$n" -v sts="$sts" -v caller="${CTEST_CASE_CALLER:-}" '
  function num(key,   i, a) { for (i = 4; i <= NF; i++) { split($i, a, "="); if (a[1] == key && a[2] ~ /^[0-9]+$/) return a[2] + 0 } bad = 1; return 0 }
  BEGIN { split(sts, st, " "); for (i = 1; i < ARGC; i++) shard[ARGV[i]] = i - 1 }
  $1 == "sweep-cases:" && $2 == "shard" && $3 == shard[FILENAME] "/" n {
    k = shard[FILENAME] + 1; seen[k]++
    t = num("total"); s = num("selected"); f = num("fresh"); c = num("cached"); p = num("partial")
    if (have && t != total) differ = 1
    total = t; have = 1; sel += s; fresh += f; cached += c; part += p; open[k] = s - f - c - p; unproven += s - f - c - p
  }
  END {
    for (k = 1; k <= n; k++) {
      if (seen[k] != 1) missing++
      else if (st[k] != 0 && open[k] == 0) drop = 1
      if (st[k] != 0) failed = 1
    }
    printf "sweep-cases: all shards: cases=%d fresh=%d cached=%d partial=%d unproven=%d%s\n", total, fresh, cached, part, unproven, missing ? " (shards without a report: " missing ")" : ""
    if (part && !failed && !missing) printf "SKIP: sweep-cases: %d cases ran only partially (ISWEEP_N, OOM_N, ISWEEP_NOFORK or max_n)\n", part
    if (drop) exit 3
    if (failed) exit 0
    if (missing || bad || differ) { printf "FAIL: sweep-cases: %d of %d shards sent no usable report\n", missing, n; exit 1 }
    if (sel != total || unproven != 0) { printf "FAIL: sweep-cases: %d cases, %d ran or were cached, %d without a PASS\n", total, sel - unproven, total - sel + unproven; exit 1 }
    if (total == 0 && caller == "") { print "FAIL: sweep-cases: no case ran"; exit 1 }
  }' "$@"
  verdict=$?
  [ "$verdict" = 0 ] || rc=1
  if [ "$verdict" = 3 ]; then
    echo "FAIL: sweep-cases: a shard passed every case yet exited nonzero: voiding every cached case in $ledger"
    printf '\nsc1\tDROP\n' >> "$ledger"
  fi
fi
[ -z "${CTEST_CASE_CALLER:-}" ] || [ "$rc" != 0 ] || echo "SKIP: sweep-cases: partial run, the caller set $CTEST_CASE_CALLER"
exit "$rc"
