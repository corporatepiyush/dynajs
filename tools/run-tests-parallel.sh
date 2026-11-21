#!/usr/bin/env bash
# tools/run-tests-parallel.sh SUITE... -- run suites through tools/run-suite.sh in three waves; exit 0 only when all pass.
# Waves (tools/run-suite.sh --classify): par at DEV_JOBS (CPU count), then db+net at DEV_SOLO_JOBS ((DEV_JOBS+1)/2; db suites
#   on private port slots, serial when RUN_SUITE_DB_SLOTS=0), then excl strictly serial. Longest first by DEV_SUITE_TIMES.
# DEV_SOLO_AFTER="FILE...": the excl wave starts once every file exists (a caller's parallel lanes ended), after
#   DEV_SOLO_AFTER_SECS (3600) at the latest, with a WARN line.
# Skips (tools/run-suite.sh convention): a suite skipped whole is listed and never in the pass count; parts are totalled.
# Exit 1 = a suite failed, 3 = new entries in the cwd (a suite wrote a cwd-relative path; build.sh outputs .obj*/dynajs are exempt), 2 = usage.
# DEV_FAIL_TAIL lines of each failed suite's output (30; 0 = none); RTP_OUT_DIR keeps per-suite logs (<path with _>.log).
# Per-suite env (DYNAJS, EXTRA_ARGS, DEV_SUITE_*, RUN_SUITE_*, DYNA_LOG, DYNA_TEST_*) is documented in tools/run-suite.sh.
set -uo pipefail
export LC_NUMERIC=C
HERE=$(cd "$(dirname "$0")" && pwd)
RUN_SUITE="$HERE/run-suite.sh"
JOBS=${DEV_JOBS:-$( (command -v nproc >/dev/null 2>&1 && nproc) || sysctl -n hw.ncpu 2>/dev/null || echo 4 )}
NET_JOBS=${DEV_SOLO_JOBS:-$(( (JOBS + 1) / 2 ))}
TAIL=${DEV_FAIL_TAIL:-30}
export DYNAJS=${DYNAJS:-./dynajs}
export RUN_SUITE_TAG=${RUN_SUITE_TAG:-rtp}
for v in JOBS NET_JOBS; do case ${!v} in ''|*[!0-9]*|0) echo "FAIL: $v must be a positive integer (got '${!v}')" >&2; exit 2 ;; esac; done
case $TAIL in ''|*[!0-9]*) echo "FAIL: DEV_FAIL_TAIL must be a non-negative integer" >&2; exit 2 ;; esac
[ $# -gt 0 ] || { echo "Usage: $0 test_file.js..." >&2; exit 2; }
[ -x "$DYNAJS" ] || { echo "FAIL: binary $DYNAJS not found or not executable" >&2; exit 1; }
for t in "$@"; do [ -f "$t" ] || { echo "FAIL: test file $t not found" >&2; exit 1; }; done
if [ -z "${DYNA_LOG+x}" ] && [ -d "$HERE/../.agent-work" ]; then export DYNA_LOG=$(cd "$HERE/.." && pwd)/.agent-work/test.log; fi
export DYNA_LOG=${DYNA_LOG:-}
dlog(){ [ -n "$DYNA_LOG" ] || return 0; local IFS=$'\t' u; if [ -n "${EPOCHREALTIME:-}" ]; then u=${EPOCHREALTIME//[.,]/}; else u=$(( $(date +%s) * 1000000 )); fi; printf '%(%Y-%m-%d %H:%M:%S)T.%03d\t%s\n' $(( u / 1000000 )) $(( u / 1000 % 1000 )) "$*" >> "$DYNA_LOG" 2>/dev/null; }
now_s(){ local u=${EPOCHREALTIME:-$SECONDS}; printf '%s' "${u/,/.}"; }

SUITE_TIMES=${DEV_SUITE_TIMES:-.prepush/suite-times.tsv}
mkdir -p .obj "$(dirname "$SUITE_TIMES")" "${DYN_TEST_POOL:-$HERE/../.prepush/test-pool}" 2>/dev/null
grep -qE "${DB_RE:-(ensure(Postgres|Redis)|services_hold)}" "$@" 2>/dev/null && [ "${RUN_SUITE_DB_SLOTS:-24}" != 0 ] && mkdir -p "${RUN_SUITE_SLOT_DIR:-$HERE/../.agent-work/test-slots}" 2>/dev/null
ROOT0=$(ls -A . | LC_ALL=C sort)
TMPDIR_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/dyna_test_XXXXXX") || exit 2
export RUN_SUITE_TMP=$TMPDIR_ROOT
[ -n "${RTP_OUT_DIR:-}" ] && mkdir -p "$RTP_OUT_DIR"
stop_workers(){ local j; for j in $(jobs -p); do pkill -TERM -P "$j" 2>/dev/null; kill -TERM "$j" 2>/dev/null; done; wait; }
trap 'rm -rf "$TMPDIR_ROOT"' EXIT
trap 'stop_workers; exit 130' INT TERM

par=() net=() excl=()
while IFS=$'\t' read -r w t; do
  case $w in
    excl) excl+=("$t") ;;
    db) if [ "${RUN_SUITE_DB_SLOTS:-24}" = 0 ]; then excl+=("$t"); else net+=("$t"); fi ;;
    net) net+=("$t") ;;
    *) par+=("$t") ;;
  esac
done < <("$RUN_SUITE" --classify "$@")
ndb=$(grep -lE "${DB_RE:-(ensure(Postgres|Redis)|services_hold)}" ${net[@]+"${net[@]}"} /dev/null 2>/dev/null | grep -c . || true)
longest_first(){
  [ "$#" -gt 0 ] || return 0
  if [ -f "$SUITE_TIMES" ]; then
    printf '%s\n' "$@" | awk -F'\t' 'FILENAME != "-" { v[$2] = $1; next } { print ($0 in v ? v[$0] : 1e9) "\t" $0 }' "$SUITE_TIMES" - \
      | sort -t$'\t' -k1,1gr | cut -f2-
  else printf '%s\n' "$@"; fi
}
mapfile -t par < <(longest_first ${par[@]+"${par[@]}"})
mapfile -t net < <(longest_first ${net[@]+"${net[@]}"})
mapfile -t excl < <(longest_first ${excl[@]+"${excl[@]}"})
if [ "$(( ${#par[@]} + ${#net[@]} + ${#excl[@]} ))" != "$#" ]; then
  echo "FAIL: runner integrity -- $# suites given, $(( ${#par[@]} + ${#net[@]} + ${#excl[@]} )) scheduled" >&2
  exit 1
fi
echo "$(date +%T) suites: $# to run, ${#par[@]} parallel (P=$JOBS), $(( ${#net[@]} - ndb )) net + $ndb db (P=$NET_JOBS, private server per suite), ${#excl[@]} exclusive"
dlog "$RUN_SUITE_TAG" RUN "$# suites" "P=$JOBS P_NET=$NET_JOBS"

n=0
run_one(){
  local k=$1 t=$2 o rc kind secs slot nskip=0 whole=0
  if [ -n "${RTP_OUT_DIR:-}" ]; then o="$RTP_OUT_DIR/$(printf '%s' "$t" | tr / _).log"; else o="$TMPDIR_ROOT/$k.out"; fi
  printf '%s\n' "$o" > "$TMPDIR_ROOT/$k.log"
  RUN_SUITE_VERDICT="$TMPDIR_ROOT/$k.v" "$RUN_SUITE" "$t" "$o"
  rc=$?
  read -r kind secs slot nskip whole 2>/dev/null < "$TMPDIR_ROOT/$k.v" || { kind=FAIL; secs=0; }
  if [ "$rc" = 0 ] && [ "${nskip:-0}" != 0 ]; then
    printf '%s\t%s\t%s\n' "$nskip" "${whole:-0}" "$t" > "$TMPDIR_ROOT/$k.skip"
    if [ "${whole:-0}" = 1 ]; then echo "$(date +%T) SKIP whole $t (${secs}s)"; else echo "$(date +%T) SKIPPED $nskip in $t"; fi
  fi
  echo "$rc $t" > "$TMPDIR_ROOT/$k.rc"
  printf '%s\t%s\n' "$secs" "$t" > "$TMPDIR_ROOT/$k.time"
  [ "$rc" = 0 ] || echo "$(date +%T) FAIL rc=$rc $t (${secs}s)"
}
wave(){
  local width=$1 running=0 t; shift
  for t in "$@"; do
    if [ "$running" -ge "$width" ]; then wait -n; running=$((running - 1)); fi
    n=$((n + 1)); printf '%s\n' "$t" > "$TMPDIR_ROOT/$n.name"
    run_one "$n" "$t" &
    running=$((running + 1))
  done
  wait
}
T0=$SECONDS
wave "$JOBS" ${par[@]+"${par[@]}"}
echo "$(date +%T) parallel wave: $((SECONDS - T0))s"; T1=$SECONDS
wave "$NET_JOBS" ${net[@]+"${net[@]}"}
echo "$(date +%T) net+db wave: $((SECONDS - T1))s"
if [ "${#excl[@]}" -gt 0 ] && [ -n "${DEV_SOLO_AFTER:-}" ]; then
  limit=$((SECONDS + ${DEV_SOLO_AFTER_SECS:-3600}))
  for f in $DEV_SOLO_AFTER; do
    while [ ! -e "$f" ] && [ "$SECONDS" -lt "$limit" ]; do sleep 1; done
    [ -e "$f" ] || echo "$(date +%T) WARN: $f did not appear; the exclusive wave runs anyway"
  done
fi
T2=$SECONDS
wave 1 ${excl[@]+"${excl[@]}"}
echo "$(date +%T) exclusive wave: $((SECONDS - T2))s; total $((SECONDS - T0))s"

if mkdir -p "$(dirname "$SUITE_TIMES")" 2>/dev/null; then
  { cat "$TMPDIR_ROOT"/*.time 2>/dev/null; [ -f "$SUITE_TIMES" ] && cat "$SUITE_TIMES"; } \
    | awk -F'\t' 'NF == 2 && $2 !~ /^\// && !seen[$2]++' > "$SUITE_TIMES.tmp" 2>/dev/null && mv "$SUITE_TIMES.tmp" "$SUITE_TIMES"
fi

fail=0 failed=()
box(){ echo "-----------------------------------------------------------------"; echo "$1"; if [ "$TAIL" -gt 0 ] && [ -f "$2" ]; then echo "Output:"; tail -"$TAIL" "$2" | sed 's/^/  /'; fi; echo "-----------------------------------------------------------------"; }
verdicts=$(ls "$TMPDIR_ROOT"/*.rc 2>/dev/null | wc -l | tr -d ' ')
if [ "$verdicts" != "$n" ]; then
  fail=$((fail + 1))
  failed+=("runner integrity: $verdicts of $n launched suites wrote a verdict (a worker died before reporting)")
  box "FAIL: runner integrity -- $verdicts verdict files for $n launched suites; a worker was killed before it could report. This is NOT a pass." /dev/null
fi
for rcf in "$TMPDIR_ROOT"/*.rc; do
  [ -e "$rcf" ] || continue
  read -r rc t < "$rcf"
  b=${rcf%.rc}
  read -r kind _ 2>/dev/null < "$b.v" || kind=FAIL
  o=$(cat "$b.log" 2>/dev/null)
  case $rc in ''|*[!0-9]*) fail=$((fail + 1)); failed+=("$(cat "$b.name" 2>/dev/null) (verdict file holds '$rc')"); continue ;; esac
  [ "$rc" = 0 ] && continue
  fail=$((fail + 1))
  case $kind in
    TIMEOUT) failed+=("TIMEOUT: $t (external bound, exit $rc)"); box "TIMEOUT: $t (external bound, exit $rc)" "$o" ;;
    OWN) failed+=("$t (exit $rc -- the suite's OWN exit; no external bound fired)"); box "FAIL: $t (exit $rc -- the suite's OWN exit; no external bound fired)" "$o" ;;
    PRINTED) failed+=("$t (printed FAIL but exited 0 -- suite does not propagate failure)"); box "FAIL: $t (printed FAIL but exited 0 -- the suite's checks failed without a nonzero exit)" "$o" ;;
    BLACKBOX) failed+=("$t (blackbox suite printed neither 'all tests passed' nor 'ALL-SKIP')"); box "FAIL: $t (blackbox suite printed neither 'all tests passed' nor 'ALL-SKIP')" "$o" ;;
    *) failed+=("$t (exit $rc)"); box "FAIL: $t (exit $rc)" "$o" ;;
  esac
done

BUILD_OUTS=$( { echo dynajs; grep -oE '\.obj[-A-Za-z0-9_]*' "$HERE/../build.sh" 2>/dev/null; } | LC_ALL=C sort -u)
new=$(comm -13 <(printf '%s\n' "$ROOT0") <(ls -A . | LC_ALL=C sort) | grep -vxF -f <(printf '%s\n' "$BUILD_OUTS"))
dlog "$RUN_SUITE_TAG" DONE "$n suites" "$fail failed" "$(cat "$TMPDIR_ROOT"/*.skip 2>/dev/null | awk -F'\t' '$2 == 1 { c++ } END { print c + 0 }') skipped whole" "$((SECONDS - T0))s"
if [ -n "$new" ]; then
  echo "FAIL: new entries in the repo root (a suite wrote a cwd-relative path):"
  printf '  %q\n' $new
fi
allskips=$(cat "$TMPDIR_ROOT"/*.skip 2>/dev/null | LC_ALL=C sort -t$'\t' -k3,3)
nwhole=$(printf '%s\n' "$allskips" | awk -F'\t' '$2 == 1 { c++ } END { print c + 0 }')
if [ "$nwhole" != 0 ]; then
  echo "  SKIPPED WHOLE (not passes): $nwhole of $n suites"
  printf '%s\n' "$allskips" | awk -F'\t' '$2 == 1 { print "    " $3 }'
fi
printf '%s\n' "$allskips" | awk -F'\t' '$2 == 0 && $1 { c += $1; s++ } END { if (s) printf "  SKIPPED parts: %d skipped cases or parts in %d passing suites (a skip is not a pass)\n", c, s }'
if [ "$fail" -eq 0 ]; then
  how="(${#excl[@]} exclusive, ${#net[@]} net+db at $NET_JOBS, ${#par[@]} parallel at $JOBS; $((SECONDS - T0))s)"
  if [ "$nwhole" = 0 ]; then echo "  all $n test suites passed $how"
  else echo "  $((n - nwhole)) of $n test suites passed, $nwhole skipped whole, 0 failed $how"; fi
else
  echo "FAIL: $fail of $n test suites failed:"
  for ft in "${failed[@]}"; do echo "  - $ft"; done
fi
[ -n "$new" ] && exit 3
[ "$fail" -eq 0 ] || exit 1
exit 0
