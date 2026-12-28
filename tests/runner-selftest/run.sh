#!/usr/bin/env bash
# tests/runner-selftest/run.sh [RUNNER] -- prove tools/run-tests-parallel.sh + tools/run-suite.sh with stub suites on a stub engine.
# Groups (SELFTEST_ONLY=a,b; default all): verdict (exit 1, printed FAIL, silent = pass, spin/blocked -> TIMEOUT), orphan
#   (helpers die with suite and runner), slots (// slots: N cap weight), db (distinct port pairs, REQUIRED=1, overlap), busy
#   (a slot whose port already listens is skipped and kept), noslots (RUN_SUITE_DB_SLOTS=0: serial, no port env, preset REQUIRED kept), leak (detached listener on the slot port -> LEAK + killed), tmp
#   (private TMPDIR per suite, removed), root (cwd debris -> exit 3; runner infra and build.sh outputs are no debris), solo (// solo: serial, after
#   the parallel wave), skips (counter fixtures; parts and whole
#   skips in runner, ledger, ctest and static totals, also for cached and pre-column rows; needs ./dynajs and a C compiler),
#   bb (blackbox needs a pass marker), log (DYNA_LOG START/END, ledger row), sweepcase (per-case sweep ledger; needs the
#   built tree and a C compiler), ctkey (ctest per-target keys:
#   record, every fallback, content, env and mid-run edit; needs the built tree and a C compiler), ctkeng (a copy of
#   the tree: an engine function edit moves an engine-linking target's key). Ports SELFTEST_PORT_BASE (45500)
#   and +1000; needs nc + lsof|ss for busy/leak.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
RUNNER="${1:-$root/tools/run-tests-parallel.sh}"
work=$(mktemp -d "${TMPDIR:-/tmp}/runner-selftest.XXXXXX")
B=${SELFTEST_PORT_BASE:-45500}
trap 'pkill -f "$work/helper.sh" 2>/dev/null; [ -f "$work/busy.pid" ] && kill "$(cat "$work/busy.pid")" 2>/dev/null; rm -rf "$work"' EXIT INT TERM
want(){ [ -z "${SELFTEST_ONLY:-}" ] || [[ ",$SELFTEST_ONLY," == *",$1,"* ]]; }
listening(){ { lsof -nP -tiTCP:"$1" -sTCP:LISTEN 2>/dev/null || ss -Hltn "sport = :$1" 2>/dev/null; } | grep . >/dev/null; }
export -f listening

cat > "$work/dyna" <<'EOF'
#!/usr/bin/env bash
for a in "$@"; do f="$a"; done
name=$(basename "$f" .js); d=$(dirname "$f")
peak(){ mkdir "$d/live.$name"; ls -d "$d"/live.* | wc -l | tr -d ' ' >> "$d/peaks.$PEAKS"; sleep "$1"; rmdir "$d/live.$name"; }
case "$name" in
  exits1)      echo "starting"; echo "boom"; exit 1 ;;
  prints_fail) echo "checking 3 things"; echo "  FAIL  thing two is wrong"; exit 0 ;;
  silent)      exit 0 ;;
  spin)        while :; do :; done ;;
  blocks)      exec 3<>/dev/tcp-not-a-real-host/9 2>/dev/null || { sleep 600; } ;;
  ok1)         echo "ok 1"; echo "all checks passed"; exit 0 ;;
  ok2)         echo "ok 2"; exit 0 ;;
  orphan_exit) sh -c "'$d/helper.sh' >/dev/null 2>&1 &"; echo "helper started"; exit 0 ;;
  orphan_hang) sh -c "'$d/helper.sh' >/dev/null 2>&1 &"; sleep 600 ;;
  wide*)       peak 0.4; exit 0 ;;
  db_*|plain_env) echo "${DYNA_TEST_PG_PORT-unset}|${DYNA_TEST_REDIS_PORT-unset}|${DYNA_TEST_SERVICES_REQUIRED-unset}" > "$d/ports.$name"; [ "$name" = plain_env ] || peak 1; exit 0 ;;
  leak)        ( set -m; nc -l 127.0.0.1 "$DYNA_TEST_REDIS_PORT" </dev/null >/dev/null 2>&1 & echo $! > "$d/leak.pid" )
               i=0; while ! listening "$DYNA_TEST_REDIS_PORT" && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done; echo "listening on $DYNA_TEST_REDIS_PORT"; exit 0 ;;
  tmp_*)       echo "$TMPDIR" > "$d/tmpdir.$name"; touch "$TMPDIR/x" && [ -w "$TMPDIR" ] || exit 1; sleep 0.5; exit 0 ;;
  debris)      echo x > debris_from_suite.txt; exit 0 ;;
  buildout)    mkdir -p .obj-fuzz-nc .obj-fuzz; exit 0 ;;
  parslow)     sleep 1; touch "$d/par.done"; exit 0 ;;
  solo*)       { [ -e "$d/par.done" ] && echo after || echo before; } >> "$d/solo.saw"; [ -z "${GATE_FILE:-}" ] || { [ -e "$GATE_FILE" ] && echo late || echo early; } >> "$d/solo.gate"; peak 0.3; exit 0 ;;
  skip_kit)    echo "SKIP: [one] why"; echo "SKIP: [two] why"; echo "skip_kit: 3 passed, 0 failed, 2 SKIPPED (3 checks, 1 ms)"; exit 0 ;;
  skip_all)    echo "SKIP: [one] why"; echo "skip_all: 0 passed, 0 failed, 1 SKIPPED (0 checks, 1 ms)"; exit 0 ;;
  skip_live)   echo "skip_live: SKIP -- no server ALL-SKIP"; exit 0 ;;
  bb_silent)   exit 0 ;;
  bb_pass)     echo "all tests passed"; exit 0 ;;
esac
exit 0
EOF
chmod +x "$work/dyna"
mk(){ printf '%s\n' "${2:-// nothing}" > "$work/$1.js"; }
for s in exits1 prints_fail silent spin blocks ok1 ok2 orphan_exit orphan_hang plain_env tmp_a tmp_b debris buildout parslow; do mk $s; done
mk db_a 'const p = await ensurePostgres();'; mk db_b 'const r = await ensureRedis();'; mk db_busy 'await ensurePostgres();'; mk leak 'await ensureRedis();'
for s in solo1 solo2 solo3; do mk $s $'// flags:\n// solo: timing'; done
mkdir -p "$work/tests/blackbox" "$work/cwd" "$work/cwd_clean" "$work/cwd_debris" "$work/cwd_build" "$work/cwd_mixed"
printf '// nothing\n' > "$work/tests/blackbox/bb_silent.js"; printf '// nothing\n' > "$work/tests/blackbox/bb_pass.js"
printf '#!/bin/sh\nwhile :; do sleep 1; done\n' > "$work/helper.sh"; chmod +x "$work/helper.sh"
helpers(){ pgrep -f "$work/helper.sh" | wc -l | tr -d ' '; }
: > "$work/times.tsv"
rtx(){ local cwd=$1; shift; cd "$cwd" && exec env -u DYNA_TEST_PG_PORT -u DYNA_TEST_REDIS_PORT -u DYNA_TEST_SERVICES_REQUIRED -u RUN_SUITE_LEDGER \
  DYNA_LOG="$work/test.log" RUN_SUITE_SLOT_DIR="$work/slots" RUN_SUITE_PG_BASE=$B RUN_SUITE_REDIS_BASE=$((B + 1000)) RUN_SUITE_DB_SLOTS=4 \
  DEV_SUITE_TIMES="$work/times.tsv" DYNAJS="$work/dyna" "$@"; }
rt(){ ( rtx "$@" ); }
fail=0
note(){ printf '  %-6s %s\n' "$1" "$2"; }
ok(){ if eval "$1"; then note ok "$2"; else note FAIL "$2"; fail=$((fail + 1)); fi; }

if want verdict; then
  echo "== verdict: 7 stub suites, 4 broken"
  out="$work/out.log"
  rt "$work/cwd_clean" DEV_JOBS=4 DEV_SUITE_TIMEOUT=8 DEV_SUITE_CPU_TIMEOUT=4 "$RUNNER" "$work/exits1.js" "$work/prints_fail.js" "$work/silent.js" \
    "$work/spin.js" "$work/blocks.js" "$work/ok1.js" "$work/ok2.js" >"$out" 2>&1
  rc=$?
  sed 's/^/    /' "$out" | grep -vE '^\s*$' | tail -12
  ok '[ "$rc" = 1 ]' "runner exited 1 (rc=$rc)"
  ok 'grep -q "FAIL: .*exits1.js (exit 1)" "$out"' "exits 1 -> FAIL"
  ok 'grep -q "printed FAIL but exited 0" "$out"' "prints FAIL + exit 0 -> FAIL"
  ok '! grep "^FAIL" "$out" | grep silent.js >/dev/null' "a silent suite is NOT a failure"
  ok 'grep -q "TIMEOUT: .*spin.js" "$out"' "infinite spin -> TIMEOUT (default bound)"
  ok 'grep -q "TIMEOUT: .*blocks.js" "$out"' "blocked syscall -> TIMEOUT (default wall bound)"
  ok 'grep -q "FAIL: 4 of 7 test suites failed" "$out"' "exactly 4 of 7 counted"
  ok '! grep "^FAIL" "$out" | grep "ok[12].js" >/dev/null' "the sound suites were not reported"
  ok '! grep -q "new entries" "$out"' "runner infra (.obj, times, pool) is not cwd debris"
fi

if want orphan; then
  echo "== orphan helpers"
  settle(){ local i=0; while [ "$(helpers)" != 0 ] && [ $i -lt 40 ]; do sleep 0.1; i=$((i + 1)); done; }
  rt "$work/cwd" DEV_JOBS=2 DEV_SUITE_TIMEOUT=3 DEV_SUITE_CPU_TIMEOUT=3 "$RUNNER" "$work/orphan_exit.js" "$work/orphan_hang.js" >"$work/orphan.log" 2>&1
  settle; left=$(helpers)
  ok 'grep -q "TIMEOUT: .*orphan_hang.js" "$work/orphan.log" && [ "$left" = 0 ]' "a backgrounded helper dies with its suite ($left left)"
  pkill -f "$work/helper.sh" 2>/dev/null
  rtx "$work/cwd" DEV_JOBS=1 DEV_SUITE_TIMEOUT=60 "$RUNNER" "$work/orphan_hang.js" >"$work/orphan2.log" 2>&1 &
  rp=$!
  i=0; while [ "$(helpers)" = 0 ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
  kill -TERM "$rp"; wait "$rp" 2>/dev/null
  settle; left=$(helpers)
  ok '[ "$left" = 0 ]' "an interrupted runner leaves no suite helper behind ($left left)"
  pkill -f "$work/helper.sh" 2>/dev/null
fi

if want slots; then
  echo "== // slots: N"
  for w in wide1 wide2 wide3; do printf '// flags:\n// slots: 2\n' > "$work/$w.js"; done
  printf '// slots: 9\n' > "$work/wide9.js"
  wides(){ rt "$work/cwd" PEAKS=$1 DYN_TEST_POOL="$work/pool.$1" DYN_TEST_CAP=$2 DYN_TEST_SLOT_HELD= DEV_JOBS=4 DEV_SUITE_TIMEOUT=20 \
    "$RUNNER" "$work/wide1.js" "$work/wide2.js" "$work/wide3.js" >"$work/wide.$1.log" 2>&1; }
  wides cap2 2; wrc=$?
  peak=$(sort -n "$work/peaks.cap2" 2>/dev/null | tail -1); runs=$(wc -l < "$work/peaks.cap2" 2>/dev/null | tr -d ' ')
  ok '[ "$wrc" = 0 ] && [ "$runs" = 3 ] && [ "$peak" = 1 ]' "three 'slots: 2' suites under a cap of 2 ran one at a time (rc=$wrc runs=$runs peak=$peak)"
  wides cap6 6; wrc=$?
  peak=$(sort -n "$work/peaks.cap6" 2>/dev/null | tail -1)
  ok '[ "$wrc" = 0 ] && [ "${peak:-0}" -ge 2 ]' "under a cap of 6 they overlap (peak ${peak:-0})"
  rt "$work/cwd" PEAKS=cap9 DYN_TEST_POOL="$work/pool.cap9" DYN_TEST_CAP=2 DYN_TEST_SLOT_HELD= DEV_JOBS=2 DEV_SUITE_TIMEOUT=20 \
    "$RUNNER" "$work/wide9.js" >"$work/wide9.log" 2>&1; wrc=$?
  ok '[ "$wrc" = 0 ]' "'slots: 9' under a cap of 2 is clamped and runs"
fi

if want db; then
  echo "== DB port slots"
  rt "$work/cwd" PEAKS=db DEV_JOBS=4 DEV_SOLO_JOBS=2 "$RUNNER" "$work/db_a.js" "$work/db_b.js" "$work/plain_env.js" >"$work/db.log" 2>&1; drc=$?
  pa= ra= qa= pb= rb= qb= pp=; IFS="|" read -r pa ra qa < "$work/ports.db_a" 2>/dev/null; IFS="|" read -r pb rb qb < "$work/ports.db_b" 2>/dev/null; IFS="|" read -r pp _ < "$work/ports.plain_env" 2>/dev/null
  dpeak=$(sort -n "$work/peaks.db" 2>/dev/null | tail -1)
  ok '[ "$drc" = 0 ] && grep -q "1 net + 2 db\|0 net + 2 db" "$work/db.log"' "db suites classified into the db wave (rc=$drc)"
  ok '[ -n "${pa:-}" ] && [ -n "${pb:-}" ] && [ "${pa:-}" != "${pb:-}" ] && [ "${ra:-}" != "${rb:-}" ]' "two concurrent DB suites got distinct port pairs (pg ${pa:-}/${pb:-}, redis ${ra:-}/${rb:-})"
  ok '[ -n "$pa$pb" ] && [ $((${ra:-0} - ${pa:-0})) = 1000 ] && [ $((${rb:-0} - ${pb:-0})) = 1000 ] && [ "$pa" -ge $B ] && [ "$pa" -lt $((B + 4)) ] && [ "$pb" -ge $B ] && [ "$pb" -lt $((B + 4)) ]' "each pair is base+k / redis base+k, k < RUN_SUITE_DB_SLOTS"
  ok '[ "${qa:-}" = 1 ] && [ "${qb:-}" = 1 ]' "DYNA_TEST_SERVICES_REQUIRED=1 for DB suites (got ${qa:-} ${qb:-})"
  ok '[ "${dpeak:-0}" = 2 ]' "the two DB suites overlapped (peak ${dpeak:-0}): isolation, not serialisation"
  ok '[ "${pp:-}" = unset ]' "a non-DB suite gets no port slot (${pp:-})"
  ok '[ -z "$(ls -A "$work/slots" 2>/dev/null)" ]' "every slot released after the run"
fi

have_listen=0; command -v nc >/dev/null 2>&1 && { command -v lsof >/dev/null 2>&1 || command -v ss >/dev/null 2>&1; } && have_listen=1
if want noslots; then
  echo "== RUN_SUITE_DB_SLOTS=0 (docker: one shared server)"
  rm -f "$work/ports.db_a" "$work/ports.db_b" "$work/peaks.noslots"
  rt "$work/cwd" PEAKS=noslots RUN_SUITE_DB_SLOTS=0 DYNA_TEST_SERVICES_REQUIRED= DEV_JOBS=4 DEV_SOLO_JOBS=4 "$RUNNER" "$work/db_a.js" "$work/db_b.js" >"$work/noslots.log" 2>&1; nrc=$?
  pa= ra= qa= pb= rb= qb=; IFS="|" read -r pa ra qa < "$work/ports.db_a" 2>/dev/null; IFS="|" read -r pb rb qb < "$work/ports.db_b" 2>/dev/null
  npeak=$(sort -n "$work/peaks.noslots" 2>/dev/null | tail -1)
  ok '[ "$nrc" = 0 ] && [ "${npeak:-0}" = 1 ] && [ "$(wc -l < "$work/peaks.noslots" | tr -d " ")" = 2 ]' "without slots the DB suites share one server, so they run one at a time (peak ${npeak:-none})"
  ok '[ "${pa:-}" = unset ] && [ "${pb:-}" = unset ] && [ "${ra:-}" = unset ]' "and get no port env (pg ${pa:-} ${pb:-})"
  ok '[ -f "$work/ports.db_a" ] && [ "${qa-x}" = "" ] && [ "${qb-x}" = "" ]' "a preset empty DYNA_TEST_SERVICES_REQUIRED is kept (got [${qa-}] [${qb-}])"
fi

if want busy; then
  echo "== busy slot skipped"
  if [ $have_listen = 0 ]; then note SKIP "no nc + lsof/ss on this host"; else
    rm -f "$work/ports.db_busy"
    ( set -m; nc -l 127.0.0.1 $B </dev/null >/dev/null 2>&1 & echo $! > "$work/busy.pid" )
    i=0; while ! listening $B && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
    rt "$work/cwd" PEAKS=busy DEV_JOBS=2 "$RUNNER" "$work/db_busy.js" >"$work/busy.log" 2>&1; brc=$?
    IFS="|" read -r pq _ < "$work/ports.db_busy" 2>/dev/null
    ok '[ "$brc" = 0 ] && [ -n "${pq:-}" ] && [ "$pq" != $B ]' "a slot whose port already listens is skipped (got pg ${pq:-none}, busy :$B)"
    ok 'listening $B && ! grep -q "LEAK" "$work/busy.log"' "the foreign listener on :$B was neither reported nor killed"
    kill "$(cat "$work/busy.pid")" 2>/dev/null; rm -f "$work/busy.pid"
  fi
fi

if want leak; then
  echo "== LEAK"
  if [ $have_listen = 0 ]; then note SKIP "no nc + lsof/ss on this host"; else
    rt "$work/cwd" DEV_JOBS=2 "$RUNNER" "$work/leak.js" >"$work/leak.log" 2>&1; lrc=$?
    lp=$(cat "$work/leak.pid" 2>/dev/null)
    ok '[ "$lrc" = 0 ] && grep -qE "LEAK .*leak.js left a server on :$((B + 1000))" "$work/leak.log"' "a listener left on the slot port is reported (LEAK line)"
    ok '[ -n "$lp" ] && ! kill -0 "$lp" 2>/dev/null && ! listening $((B + 1000))' "and killed (pid ${lp:-none})"
    ok 'grep -qE "	LEAK	.*leak.js	:$((B + 1000)) pid" "$work/test.log"' "and logged to DYNA_LOG"
    [ -n "$lp" ] && kill "$lp" 2>/dev/null
  fi
fi

if want tmp; then
  echo "== private TMPDIR"
  rt "$work/cwd" DEV_JOBS=4 "$RUNNER" "$work/tmp_a.js" "$work/tmp_b.js" >"$work/tmp.log" 2>&1; trc=$?
  ta=$(cat "$work/tmpdir.tmp_a" 2>/dev/null); tb=$(cat "$work/tmpdir.tmp_b" 2>/dev/null)
  ok '[ "$trc" = 0 ] && [ -n "$ta" ] && [ -n "$tb" ] && [ "$ta" != "$tb" ]' "each suite has its own writable TMPDIR ($ta vs $tb)"
  ok '[ ! -e "$ta" ] && [ ! -e "$tb" ]' "and it is removed after the suite"
fi

if want root; then
  echo "== cwd debris"
  rt "$work/cwd_debris" DEV_JOBS=2 "$RUNNER" "$work/debris.js" "$work/ok2.js" >"$work/debris.log" 2>&1; xrc=$?
  ok '[ "$xrc" = 3 ] && grep -q "new entries in the repo root" "$work/debris.log" && grep -q "debris_from_suite.txt" "$work/debris.log"' "a suite writing a cwd-relative file fails the run (rc=$xrc, entry named)"
  rt "$work/cwd_clean" DEV_JOBS=2 "$RUNNER" "$work/ok2.js" >"$work/clean.log" 2>&1; crc=$?
  ok '[ "$crc" = 0 ] && ! grep -q "new entries" "$work/clean.log"' "a clean run from an empty cwd reports no debris (rc=$crc)"
  rt "$work/cwd_build" DEV_JOBS=2 "$RUNNER" "$work/buildout.js" "$work/ok2.js" >"$work/build.log" 2>&1; brc=$?
  ok '[ "$brc" = 0 ] && ! grep -q "new entries" "$work/build.log"' "build.sh outputs (.obj-fuzz-nc, .obj-fuzz) made during a run are no debris (rc=$brc)"
  rt "$work/cwd_mixed" DEV_JOBS=2 "$RUNNER" "$work/buildout.js" "$work/debris.js" >"$work/mixed.log" 2>&1; mrc=$?
  ok '[ "$mrc" = 3 ] && grep -q "debris_from_suite.txt" "$work/mixed.log" && ! grep -q "obj-fuzz" "$work/mixed.log"' "the build-output allowlist hides only build outputs (rc=$mrc)"
fi

if want solo; then
  echo "== // solo:"
  rt "$work/cwd" PEAKS=solo DEV_JOBS=4 DEV_SOLO_JOBS=4 "$RUNNER" "$work/solo1.js" "$work/solo2.js" "$work/solo3.js" "$work/parslow.js" >"$work/solo.log" 2>&1; src=$?
  speak=$(sort -n "$work/peaks.solo" 2>/dev/null | tail -1)
  ok '[ "$src" = 0 ] && [ "$(wc -l < "$work/peaks.solo" | tr -d " ")" = 3 ] && [ "$speak" = 1 ]' "three '// solo:' suites ran one at a time under DEV_JOBS=4 (peak ${speak:-none})"
  ok '[ "$(grep -c after "$work/solo.saw")" = 3 ]' "and only after the parallel wave finished ($(tr '\n' ' ' < "$work/solo.saw"))"
  ( sleep 3; : > "$work/gate.res" ) &
  rt "$work/cwd" PEAKS=gate GATE_FILE="$work/gate.res" DEV_SOLO_AFTER="$work/gate.res" DEV_JOBS=4 "$RUNNER" "$work/solo1.js" "$work/ok1.js" >"$work/gate.log" 2>&1; src=$?
  wait
  ok '[ "$src" = 0 ] && [ "$(cat "$work/solo.gate")" = late ]' "DEV_SOLO_AFTER holds the solo wave until the file exists (saw $(cat "$work/solo.gate" 2>/dev/null))"
  rt "$work/cwd" PEAKS=never DEV_SOLO_AFTER="$work/never.res" DEV_SOLO_AFTER_SECS=1 DEV_JOBS=4 "$RUNNER" "$work/solo1.js" >"$work/never.log" 2>&1; src=$?
  ok '[ "$src" = 0 ] && grep -q "WARN: .*never.res did not appear" "$work/never.log"' "a file that never appears ends the wait with a WARN, not a hang"
fi

if want bb; then
  echo "== blackbox marker"
  rt "$work/cwd" DEV_JOBS=2 "$RUNNER" "$work/tests/blackbox/bb_silent.js" "$work/tests/blackbox/bb_pass.js" >"$work/bb.log" 2>&1; bbrc=$?
  ok '[ "$bbrc" = 1 ] && grep -q "FAIL: 1 of 2" "$work/bb.log" && grep -q "bb_silent.js (blackbox suite printed neither" "$work/bb.log"' "a blackbox suite without its pass marker fails, one with it passes"
fi

if want skips; then
  echo "== skips: a skipped case or suite is never counted as a pass"
  root=$(cd "$here/../.." && pwd); RS="$root/tools/run-suite.sh"; sk="$work/sk"; mkdir -p "$sk"
  count(){ printf '%s\n' "$@" > "$sk/log"; bash "$RS" --skips "$sk/log"; }
  is(){ local want=$1 what=$2 got; shift 2; got=$(count "$@"); ok '[ "$got" = "$want" ]' "count $what = $want (got $got)"; }
  is "2 0" "kit cases, not added twice" "SKIP: [a] x" "SKIP: [b] x" "s: 3 passed, 0 failed, 2 SKIPPED (3 checks, 1 ms)"
  is "3 1" "an all-skip kit suite" "s: 0 passed, 0 failed, 3 SKIPPED (0 checks, 1 ms)"
  is "4 1" "an all-skip hand-written suite" "test_y: 0 passed, 0 failed, 4 skipped"
  is "2 1" "an all-skip assertions suite" "0 assertions, 0 failures, 2 skipped"
  is "3 0" "ten passes are not zero passes" "test_z: 10 passed, 0 failed, 3 skipped"
  is "18 0" "a lowercase summary" "test_x: 77 passed, 0 failed, 18 skipped, seed 1"
  is "868 0" "a runs summary" "wpt: 1352 runs (868 skipped), 32.4 s wall, jobs 8"
  is "1 1" "a whole-file skip marker" "test_x_live: SKIP -- no server (refused) ALL-SKIP"
  is "1 1" "the blackbox marker" "bb_uring: SKIP(platform) ALL-SKIP"
  is "6 0" "labelled and indented parts" "  SKIP  no curl" "test_e2e: redis SKIPPED (no server)" "test_x: SKIPPED LOUDLY -- no tool" \
    "  cpu room: SKIP the case (one core)" "v[getdents]: SKIP (not here)" "SKIP brotli (CLI absent)"
  is "7 0" "older prose forms" "x: structuredClone checks skipped (no dyna:serialize)" "  (cap proof skipped: no truncate)" \
    "cli_repl: no script(1): the pty cases are skipped" "skip: fingerprints recorded on darwin" "-- dataframe SKIP" \
    "sigfuzz dyna mod  SKIP (not in this build)" "  (no diff on PATH: live section skipped)"
  is "0 0" "passing lines that mention skips" "  ok    a Disallowed path is SKIPPED, not fetched" "--- fallback (NEVER SKIPPED) ---" \
    "s: 1 passed, 0 failed (1 checks, 1 ms)" "  560 rules (448 with INTERVAL > 1, 40 skipped), 3360 windows" \
    "contract-traps: checked 228 (ok 228, optional-build skipped 0)" "  ok    the nofollow link is skipped" "  ok    robots: SKIPPED pages never reach the socket" "test_regexp_run_skip: 145/145 checks" "4 passed, 0 failed, 0 skipped"

  for s in skip_kit skip_all skip_live; do mk $s; done
  rm -f "$sk/ledger.tsv"
  rt "$work/cwd" RUN_SUITE_LEDGER="$sk/ledger.tsv" RUN_SUITE_BIN_HASH=h1 RTP_OUT_DIR="$sk/out" DEV_JOBS=3 "$RUNNER" "$work/skip_kit.js" "$work/skip_all.js" "$work/skip_live.js" "$work/ok1.js" >"$sk/rtp.log" 2>&1; rc=$?
  ok '[ "$rc" = 0 ]' "skips do not change the exit code (rc=$rc)"
  ok 'grep -q "SKIPPED WHOLE (not passes): 2 of 4 suites" "$sk/rtp.log" && grep -qx "    $work/skip_all.js" "$sk/rtp.log" && grep -qx "    $work/skip_live.js" "$sk/rtp.log"' "whole-skipped suites are listed"
  ok 'grep -q "2 of 4 test suites passed, 2 skipped whole" "$sk/rtp.log" && ! grep -q "all 4 test suites passed" "$sk/rtp.log"' "and are not in the pass count"
  ok 'grep -q "SKIPPED parts: 2 skipped cases or parts in 1 passing suites" "$sk/rtp.log"' "parts are totalled apart from whole suites"
  ok 'grep -qE "END	$work/skip_all.js	SKIP	" "$work/test.log" && grep -qE "END	$work/skip_kit.js	PASS	[0-9.]+s	skipped=2$" "$work/test.log"' "DYNA_LOG says SKIP or skipped=N"

  printf '%s\n' "$work/skip_kit.js" "$work/skip_all.js" "$work/skip_live.js" "$work/ok1.js" > "$sk/list"
  tot(){ ( cd "$root" && bash "$RS" --totals "$sk/ledger.tsv" h1 "$sk/out" < "$sk/list" ) > "$sk/tot.log" 2>&1; }
  want_tot="totals: 4 suites: 2 passed, 2 SKIPPED whole (not passes), 0 failed, 0 without a current result; 2 skipped cases or parts in 1 of the passed"
  tot; ok 'grep -qxF "$want_tot" "$sk/tot.log" && grep -qx "  SKIP whole  $work/skip_all.js" "$sk/tot.log" && grep -qx "  SKIP part   2 in $work/skip_kit.js" "$sk/tot.log"' "--totals reads the ledger (the cached case)"
  cut -f1-6 "$sk/ledger.tsv" > "$sk/old.tsv"; cp "$sk/old.tsv" "$sk/ledger.tsv"
  tot; ok 'grep -qxF "$want_tot" "$sk/tot.log"' "rows without skip columns are recounted from the saved log"
  rm -rf "$sk/out"
  tot; ok 'grep -q "4 passed with skip count unknown" "$sk/tot.log"' "without a log they are unknown, never zero"
  due(){ ( cd "$root" && DYNA_UGC="$sk/ugc" bash "$RS" --due "$1" h1 < "$2" ) > "$sk/due.log" 2>&1; }
  cp "$sk/ledger.tsv" "$sk/due.tsv"
  rt "$work/cwd" RUN_SUITE_LEDGER="$sk/due.tsv" RUN_SUITE_BIN_HASH=h1 RTP_OUT_DIR="$sk/out2" "$RUNNER" "$work/skip_kit.js" "$work/skip_all.js" "$work/skip_live.js" "$work/ok1.js" >"$sk/rtp2.log" 2>&1
  due "$sk/due.tsv" "$sk/list"; got=$(cat "$sk/due.log")
  ok '[ "$got" = "$(printf "%s\n%s" "$work/skip_all.js" "$work/skip_live.js")" ]' "a whole skip is never a cached pass; a pass and a part skip are"
  mk data_ok1 '// reads $DYNA_UGC/model'
  cat > "$work/dyna.data" <<'EOD'
#!/bin/sh
echo "ok"
EOD
  chmod +x "$work/dyna.data"; mkdir -p "$sk/ugc/model"; printf '%s\n' "$work/data_ok1.js" > "$sk/dlist"; : > "$sk/data.tsv"
  rt "$work/cwd" DYNAJS="$work/dyna.data" DYNA_UGC="$sk/ugc" RUN_SUITE_LEDGER="$sk/data.tsv" RUN_SUITE_BIN_HASH=h1 RTP_OUT_DIR="$sk/out3" "$RUNNER" "$work/data_ok1.js" >"$sk/rtp3.log" 2>&1
  due "$sk/data.tsv" "$sk/dlist"
  ok '[ ! -s "$sk/due.log" ] && cut -f4 "$sk/data.tsv" | grep -qE "^[0-9a-f]{40}\+[0-9a-f]{12}$"' "a suite that reads data files is keyed on them and cached"
  echo weights > "$sk/ugc/model/m.bin"; due "$sk/data.tsv" "$sk/dlist"
  ok 'grep -qx "$work/data_ok1.js" "$sk/due.log"' "a data file that appears makes it due again"
  mkdir -p "$work/m" "$work/corpus/set" "$work/lib"; echo one > "$work/corpus/v.txt"; echo one > "$work/corpus/set/a"; echo one > "$work/corpus/other"
  mk m/corpus_ok1 '// reads ../corpus/v.txt.'; mk m/corpus_ok2 'import "../lib/reader.js";'; mk lib/reader '// reads ../corpus/set'
  printf '%s\n' "$work/m/corpus_ok1.js" "$work/m/corpus_ok2.js" > "$sk/clist"; : > "$sk/corpus.tsv"
  ( cd "$root" && bash "$RS" --keys < "$sk/clist" ) > "$sk/ckeys.log" 2>&1
  awk -F'\t' -v OFS='\t' '{ print $1, 0, "1.00", $2, "h1", 0, 0, 0 }' "$sk/ckeys.log" > "$sk/corpus.tsv"
  due "$sk/corpus.tsv" "$sk/clist"
  ok '[ ! -s "$sk/due.log" ] && [ "$(cut -f4 "$sk/corpus.tsv" | grep -cE "^[0-9a-f]{40}\+c[0-9a-f]{12}$")" = 2 ]' "a suite that names a corpus path, or imports a lib that does, is keyed on it"
  echo two > "$work/corpus/other"; due "$sk/corpus.tsv" "$sk/clist"
  ok '[ ! -s "$sk/due.log" ]' "a corpus file no suite names changes no key"
  echo two > "$work/corpus/v.txt"; due "$sk/corpus.tsv" "$sk/clist"
  ok '[ "$(cat "$sk/due.log")" = "$work/m/corpus_ok1.js" ]' "a changed corpus file reruns exactly the suite that names it"
  echo one > "$work/corpus/v.txt"; echo two > "$work/corpus/set/a"; due "$sk/corpus.tsv" "$sk/clist"
  ok '[ "$(cat "$sk/due.log")" = "$work/m/corpus_ok2.js" ]' "a changed corpus file under a directory an imported lib names reruns the importer"
  printf '%s\t1\t0\t%s\th1\t0\t0\t0\n' "$work/ok1.js" "$(git hash-object "$work/ok1.js")" >> "$sk/ledger.tsv"
  ( cd "$root" && bash "$RS" --totals "$sk/ledger.tsv" h2 "$sk/out" < "$sk/list" ) > "$sk/stale.log" 2>&1
  tot; ok 'grep -q "1 failed" "$sk/tot.log" && grep -q "4 without a current result" "$sk/stale.log"' "failed and stale rows are not passes"

  mkdir -p "$sk/bin" "$sk/ct"; printf '#!/bin/sh\nexit 1\n' > "$sk/bin/docker"; chmod +x "$sk/bin/docker"
  ct(){ ( cd "$root" && env PATH="$sk/bin:$PATH" CTEST_LOGDIR="$sk/ct" DYNA_LOG="$sk/ct.dlog" P=3 tests/ctest/run.sh test-uring-tick test-uring-sendfile test-exec-close-fds ) > "$1" 2>&1; }
  ct "$sk/ct1.log"; c1=$?
  parts=$(grep -E 'PASS +test-exec-close-fds' "$sk/ct1.log" | grep -oE 'skipped-parts=[0-9]+' | cut -d= -f2); parts=${parts:-0}
  m=$([ "$parts" = 0 ] && echo 0 || echo 1)
  ok '[ "$c1" = 0 ] && grep -qE " SKIP +test-uring-tick .*ALL-SKIP" "$sk/ct1.log" && grep -qE " SKIP +test-uring-sendfile " "$sk/ct1.log"' "ctest: uring targets show SKIP (rc=$c1)"
  ok 'grep -qE " TOTAL 3 targets: 1 passed \(0 of them cached\), 2 SKIPPED \(not passes\), 0 failed; $parts skipped parts in $m passed" "$sk/ct1.log"' "ctest totals (parts=$parts)"
  ct "$sk/ct2.log"
  ok 'grep -qE " TOTAL 3 targets: 1 passed \(1 of them cached\), 2 SKIPPED \(not passes\), 0 failed; $parts skipped parts in $m passed" "$sk/ct2.log"' "ctest: cached rows keep their part count, SKIP is not cached"
  awk -F'\t' -v OFS='\t' '{ print $1, $2, $3, $4, $5 }' "$sk/ct/ledger.tsv" > "$sk/ct/l" && mv "$sk/ct/l" "$sk/ct/ledger.tsv"
  ct "$sk/ct3.log"
  ok 'grep -qE " $parts skipped parts in $m passed" "$sk/ct3.log" && ! grep -q unknown "$sk/ct3.log"' "ctest: an old row is recounted from its log"
  ok '! grep -nE "echo \"(test-[a-z0-9-]+: )?SKIP[^\"]*\"[; ]*(exit|return) 0" "$root/tests/ctest/run.sh" | grep -v ALL-SKIP' "every whole-target skip in run.sh carries ALL-SKIP"

  printf '#!/bin/sh\ncat "%s/cg.out"\n' "$sk" > "$sk/cg.sh"
  st(){ ( cd "$root" && env STATIC_LOGS="$sk/static" DYNA_LOG="$sk/st.dlog" STATIC_SELFTEST_CMD="sh $sk/cg.sh" ./dynajs tools/static-checks.js --only selftest-cmd ) > "$1" 2>&1; }
  printf 'cg: SKIP (no tool) ALL-SKIP\n' > "$sk/cg.out"
  st "$sk/st1.log"; s1=$?; st "$sk/st2.log"
  ok '[ "$s1" = 0 ] && grep -q "static-checks: 0/1 passed, 1 SKIPPED (not passes)" "$sk/st1.log" && grep -q "SKIP whole  selftest-cmd" "$sk/st1.log"' "static: a whole skip is not a pass (rc=$s1)"
  ok 'grep -q "static-checks: 0/1 passed, 1 SKIPPED" "$sk/st2.log" && ! grep -q " CACHE " "$sk/st2.log"' "static: a whole skip is not cached"
  printf 'SKIP: one thing\nSKIP: another\n' > "$sk/cg.out"; rm -rf "$sk/static"
  st "$sk/st3.log"; st "$sk/st4.log"
  ok 'grep -q "1/1 passed, 2 skipped parts in 1 passed" "$sk/st3.log" && grep -q " CACHE .*2 skipped parts" "$sk/st4.log" && grep -q "1/1 passed, 2 skipped parts in 1 passed" "$sk/st4.log"' "static: parts are counted, also cached"
  cut -f1-5 "$sk/static/ledger.tsv" > "$sk/static/l" && mv "$sk/static/l" "$sk/static/ledger.tsv"
  st "$sk/st5.log"
  ok 'grep -q "1/1 passed, 2 skipped parts in 1 passed" "$sk/st5.log"' "static: an old row is recounted from its log"
fi

if want ctkey; then
  echo "== ctest per-target keys (CTEST_KEY_V2): record, fall back, never under-select"
  ck="$work/c k"; mkdir -p "$ck"; t=test-semverk-core; rec="$ck/deps/$t.rec"
  ckr(){ local m=$1; shift; ( cd "$root" && env CTEST_LOGDIR="$ck" DYNA_LOG="$work/ck.dlog" CTEST_KEY_V2="$m" tests/ctest/run.sh "$@" ) 2>"$work/ck.err"; }
  key2(){ ckr shadow --key $t | cut -f3; }
  v1=""
  ckr shadow $t >"$work/ck1.log" 2>&1
  ok '[ -s "$rec" ] && grep -qE "PASS +$t .*key2=k4-[0-9a-f]{20} key2-skips=0 +functions=[1-9]" "$work/ck1.log"' "a passing target is recorded (log dir with a space)"
  bin=$root/.obj/test_semverk_core
  ok '[ -x "$bin" ] && ! /usr/bin/nm "$bin" | grep -q __llvm_profile_runtime' "measuring leaves the program the test built, not the instrumented one"
  cp "$rec" "$work/rec.good" 2>/dev/null
  v1=$(ckr "" --key $t | cut -f2); good=$(key2)
  ok '[ "$(ckr "" --key $t | awk -F"\t" "{ print NF }")" = 2 ] && case $good in k4-*) true ;; *) false ;; esac && [ "$good" = "$(key2)" ]' "default --key has two columns; the per-target key is stable"
  mv "$ck/deps/$t.fkey" "$work/fkey.good"; k=$(key2); echo k4-0 > "$ck/deps/$t.fkey"; k0=$(key2); mv "$work/fkey.good" "$ck/deps/$t.fkey"
  ok 'case $k in k2-*) true ;; *) false ;; esac && [ "$k0" = "$k" ] && [ "$(key2)" = "$good" ]' "a function key counts only while it equals the one stored at measurement, else the file-level key"
  mkdir -p "$work/nu"; ( cd "$root" && env CTEST_LOGDIR="$work/nu" DYNA_LOG="$work/ck.dlog" CTEST_UNITS=0 tests/ctest/run.sh $t ) >"$work/nu.log" 2>&1
  ok '[ ! -e "$work/nu/deps/$t.names" ] && grep -qE "PASS +$t .*key2=k2-" "$work/nu.log"' "CTEST_UNITS=0: no measurement, file-level key"
  sanrun(){ ( cd "$root" && env CTEST_LOGDIR="$1" CTEST_BORROW_LOGDIR="$2" DYNA_LOG="$work/ck.dlog" tests/ctest/run.sh --san $t ) >"$1.log" 2>&1; }
  sanrun "$work/sanb" "$ck"
  ok 'grep -qE "PASS +$t .*key2=k4-[0-9a-f]{20}" "$work/sanb.log" && [ -s "$work/sanb/deps/$t.names" ] && [ "$(wc -l < "$work/sanb/deps/$t.names")" -gt "$(wc -l < "$ck/deps/$t.names")" ]' "san: the function key is borrowed from the release record, sanitizer-only files counted whole"
  sanrun "$work/sann" "$work/no-release-record"
  ok 'grep -qE "PASS +$t .*key2=k2-" "$work/sann.log" && [ ! -e "$work/sann/deps/$t.names" ]' "san: without a current release record the key stays file-level"
  ckr maybe --key $t >/dev/null; bad=$?
  ok '[ "$bad" = 2 ]' "an unknown CTEST_KEY_V2 value is refused"
  ckr on $t >"$work/ck2.log" 2>&1
  ok 'grep -qE "CACHE +$t .*passed on key $good" "$work/ck2.log"' "on: the recorded key skips"
  edit(){ awk -F'\t' -v OFS='\t' "$1" "$work/rec.good" > "$rec"; }
  addline(){ awk -v add="$1" '/^Z\t/ { print add; split($0, z, "\t"); print "Z\t" z[2] + 1; next } { print }' "$work/rec.good" > "$rec"; }
  sed '$d' "$work/rec.good" > "$rec"; k=$(key2)
  ok '[ "$k" = "$v1" ]' "a truncated record falls back to the tree key"
  edit 'NR == 3 { next } { print }'; k=$(key2)
  ok '[ "$k" = "$v1" ]' "a record with a lost line falls back"
  rm -f "$rec"; k=$(key2)
  ok '[ "$k" = "$v1" ]' "no record falls back"
  edit 'NR == 1 { $2 = "0-old" } { print }'; k=$(key2)
  ok '[ "$k" = "$v1" ]' "a record from another tool version falls back"
  edit 'NR == 2 { $2 = "0123456789abcdef" } { print }'; k=$(key2)
  ok '[ "$k" = "$v1" ]' "a record of another recipe falls back"
  addline "$(printf '?\tx')"; k=$(key2)
  ok '[ "$k" = "$v1" ]' "an unknown record line falls back"
  addline "$(printf 'O\t.obj/release/none.o')"; k=$(key2)
  ok '[ "$k" = "$v1" ]' "an engine object without a depfile falls back"
  addline "$(printf 'F\t%s' "$ck/deleted.c")"; k=$(key2)
  ok '[ "$k" = "gone-$v1" ]' "a recorded file that disappeared is never a hit"
  : > "$work/ck.mark"; sleep 1; echo one > "$ck/data file"; addline "$(printf 'F\t%s' "$ck/data file")"
  a=$(key2); echo two > "$ck/data file"; b=$(key2); echo one > "$ck/data file"; c=$(key2)
  ok 'case $a in k2-*) true ;; *) false ;; esac && [ "$a" != "$good" ] && [ "$a" != "$b" ] && [ "$a" = "$c" ]' "a runtime file changes the key with its content, and only with it"
  m=$(CTK_MARK="$work/ck.mark" key2)
  ok '[ "$m" = "$v1" ] && grep -q "inputs changed while the target ran" "$work/ck.err"' "an input edited during the run keeps the tree key"
  cp "$work/rec.good" "$rec"; e=$(CFLAGS=-DCTK_SELFTEST key2)
  ok '[ "$e" != "$good" ] && [ "$(key2)" = "$good" ]' "a flag in the environment changes the key"
  printf '#!/bin/sh\nfor a; do case $a in mode=*) exit 1 ;; esac; done\nexec %s "$@"\n' "$(command -v gawk || command -v awk)" > "$work/badawk"; chmod +x "$work/badawk"
  rm -rf "$ck/ledger.tsv" "$ck/keyv2.tsv" "$ck/deps"
  CTK_AWK="$work/badawk" ckr on $t >"$work/ck3.log" 2>&1
  CTK_AWK="$work/badawk" CFLAGS=-DCTK_SELFTEST ckr on $t >"$work/ck4.log" 2>&1
  ok 'grep -qE "PASS +$t " "$work/ck3.log" && grep -qE "PASS +$t " "$work/ck4.log"' "on: a key script that fails never turns into a skip"
fi

if want sweepcase; then
  echo "== sweep case ledger (sweep-shards.sh + dyn-isweep.h): skip only an exact PASS, resume, never over-skip"
  sw="$work/sweep"; mkdir -p "$sw"
  cat > "$sw/tiny.c" <<'CEOF'
#include <signal.h>
#include <unistd.h>
#include "dynajs.h"
static JSValue tiny_flag(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
static JSValue tiny_where(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
static void tiny_init(JSContext* ctx);
#define ISWEEP_CTX_INIT tiny_init
#define ISWEEP_OOM_ONCE oom_once
#include "dyn-isweep.h"
#include "dyn-oomrt.h"
#ifndef BETA_EXTRA
#define BETA_EXTRA ""
#endif
static JSValue tiny_flag(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s = argc ? JS_ToCString(ctx, argv[0]) : NULL;
    const char* v;
    int on;
    (void)this_val;
    if (!s)
        return JS_EXCEPTION;
    v = getenv("TINY_DIE");
    if (v && !strcmp(v, s)) {
        kill(getppid(), SIGKILL);
        _exit(1);
    }
    v = getenv("TINY_HANG");
    if (v && !strcmp(v, s))
        sleep(60);
    v = getenv("TINY_FAIL");
    on = v && !strcmp(v, s);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, on);
}
static JSValue tiny_where(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *p = getenv("TINY_PARENT"), *log = getenv("TINY_WHERE");
    FILE* f;
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    if (p && log && atol(p) == (long)getpid() && (f = fopen(log, "a"))) {
        fputs("in-parent\n", f);
        fclose(f);
    }
    return JS_UNDEFINED;
}
static void tiny_init(JSContext* ctx)
{
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__flag", JS_NewCFunction(ctx, tiny_flag, "__flag", 1));
    JS_SetPropertyStr(ctx, g, "__where", JS_NewCFunction(ctx, tiny_where, "__where", 0));
    JS_FreeValue(ctx, g);
}
static const char* const cases[][2] = {
    { "al\tpha", "__where(); if (__flag('alpha')) throw new Error('forced'); const a = [1, 2].map((x) => x + 1); if (a[1] === 3) ok();\n" },
    { "beta", "__where(); if (__flag('beta')) throw new Error('forced'); let s = ''; for (let i = 0; i < 3; i++) s += i; if (s === '012') ok();" BETA_EXTRA "\n" },
    { "gamma", "__where(); if (__flag('gamma')) throw new Error('forced'); await tick(); ok();\n" },
};
static int oom_once(const char* src, long n, long* used)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    JSValue v, g;
    int rc;
    if (used && getenv("TINY_CTLDIE") && strstr(src, getenv("TINY_CTLDIE"))) {
        fputs("tiny: control abort\n", stderr);
        abort();
    }
    memset(&isw, 0, sizeof(isw));
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    if (!ctx)
        return 3;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__isweep_leak", JS_NewCFunction(ctx, isweep_leak, "__isweep_leak", 1));
    JS_SetPropertyStr(ctx, g, "__isweep_ok", JS_NewCFunction(ctx, isweep_ok, "__isweep_ok", 0));
    JS_FreeValue(ctx, g);
    JS_SetHostPromiseRejectionTracker(rt, isweep_tracker, NULL);
    oomrt_fail_at = n ? n : LONG_MAX;
    v = JS_Eval(ctx, src, strlen(src), "<oomsweep>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? 1 : 0;
    JS_FreeValue(ctx, v);
    if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    else if (js_std_loop(ctx))
        rc = 1;
    if (used)
        *used = LONG_MAX - oomrt_fail_at;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}
static int oom_fails;
static void oom_case(const char* name, const char* body)
{
    char src[1024];
    long total = 0, n, step, bad = 0, ran = 0;
    const char* skip = getenv("TINY_NOVERDICT");
    if (isweep_shard_skip())
        return;
    if (isweep_case_cached("o", name, body, 0))
        return;
    if (skip && !strcmp(skip, name))
        return;
    snprintf(src, sizeof(src), "%s%s", ISWEEP_PRE, body);
    if (getenv("OOM_N"))
        return;
    if (isweep_write_src(src) != 0 || isweep_oom_run(src, 0, &total) != 0 || total <= 0) {
        printf("  FAIL: [oom %s] control run\n", name);
        oom_fails++;
        return;
    }
    step = total > 8 ? total / 8 : 1;
    for (n = 1; n <= total; n += step, ran++)
        bad += isweep_oom_run(src, n, NULL) >= 2;
    if (bad)
        oom_fails++;
    printf("  %s: [oom %s] %ld runs over %ld allocations\n", bad ? "FAIL" : "ok", name, ran, total);
    isweep_case_done(!bad, "%ld runs over %ld allocations", ran, total);
    fflush(stdout);
}
int main(int argc, char** argv)
{
    size_t i;
    char pid[32];
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    snprintf(pid, sizeof(pid), "%ld", (long)getpid());
    setenv("TINY_PARENT", pid, 1);
    alarm(120);
    for (i = 0; !getenv("TINY_OOM_ONLY") && i < sizeof(cases) / sizeof(cases[0]); i++)
        isweep_case(cases[i][0], cases[i][1], max_n);
    if (getenv("TINY_QUIT"))
        exit(0);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        oom_case(cases[i][0], cases[i][1]);
    isweep_leave_workdir();
    rc = isweep_report("tiny");
    if (getenv("TINY_LATE"))
        return 3;
    return rc || oom_fails;
}
CEOF
  . "$root/.obj/release/flags.env"
  swo=$(tr ' ' '\n' < "$root/.obj/release/objs.list" | grep -v -e '/dyna-cli\.o$' -e '/dyna-repl\.o$' | tr '\n' ' ')
  swb(){ ( cd "$root" && $CC $CF -Isrc -Itests/lib $LDF "$@" -o "$sw/tiny" "$sw/tiny.c" $swo $LIBS ) >"$sw/build.log" 2>&1; }
  sr(){ ( cd "$root" && env -u CTEST_FRESH CTEST_CASE_KEY=k1 CTEST_CASE_DIR="$sw/c1" ENG_OBJ=.obj/release ENG_CC="$CC" ISWEEP_SHARDS=2 DYNA_LOG="$sw/dlog" TMPDIR="$sw" "$@" ./tests/ctest/sweep-shards.sh "$sw/tiny" "${SWSRC:-$sw/tiny.c}" $swo ) >"$sw/out" 2>&1; }
  tot(){ sed -n 's/^sweep-cases: all shards: cases=//p' "$sw/out"; }
  is(){ [ "$(tot)" = "$1 fresh=$2 cached=$3 partial=${4:-0} unproven=${5:-0}" ]; }
  lines(){ grep -E '^  ok: \[' "$sw/out" | sed 's/ (cached)$//' | LC_ALL=C sort; }
  fork(){ mkdir -p "$sw/$1"; cp "$sw/c1/tiny.tsv" "$sw/$1/tiny.tsv"; }
  swb; ok '[ -x "$sw/tiny" ]' "the tiny sweep builds"

  sr CTEST_CASE_KEY= TINY_WHERE="$sw/where.hand"; r=$?; hand=$(lines)
  ok '[ "$r" = 0 ] && ! grep -q "sweep-cases:\|(cached)" "$sw/out" && [ ! -e "$sw/c1" ] && [ "$(grep -c . "$sw/where.hand")" -ge 1 ]' "no key: nothing ledgered or skipped; the OOM control runs in the parent as before"
  sr TINY_WHERE="$sw/where.keyed"; r=$?; first=$(lines)
  ok '[ "$r" = 0 ] && is 6 6 0 && [ ! -e "$sw/where.keyed" ] && [ "$first" = "$hand" ]' "first keyed run: 6 fresh, no case runs in the parent, same point counts as unkeyed"
  : > "$sw/dlog"; sr; r=$?
  ok '[ "$r" = 0 ] && is 6 0 6 && [ "$(lines)" = "$first" ] && [ "$(grep -c "	case	CACHE	tiny :: " "$sw/dlog")" = 6 ]' "second run: 6 cached, same counts reprinted, 6 CACHE log lines"
  sr ISWEEP_SHARDS=3; r=$?
  ok '[ "$r" = 0 ] && is 6 0 6 && [ "$(lines)" = "$first" ]' "another shard count: each case cached exactly once"
  sr CTEST_FRESH=1; r=$?
  ok '[ "$r" = 0 ] && is 6 6 0' "CTEST_FRESH reruns every case"

  sr CTEST_CASE_DIR="$sw/die" ISWEEP_SHARDS=1 TINY_DIE=beta; r=$?
  ok '[ "$r" != 0 ] && [ "$(grep -c "	PASS	tiny	rel	" "$sw/die/tiny.tsv")" = 1 ] && grep -q "	RUN	tiny	rel	k1|[0-9a-f]*	i	beta	" "$sw/die/tiny.tsv"' "SIGKILL inside a case: only the finished case has PASS"
  sr CTEST_CASE_DIR="$sw/die" ISWEEP_SHARDS=1; r=$?
  ok '[ "$r" = 0 ] && is 6 5 1' "resume: the finished case is cached, the killed one and the rest run"
  fork kf; sr CTEST_CASE_DIR="$sw/kf" CTEST_FRESH=1 ISWEEP_SHARDS=1 TINY_DIE=beta
  sr CTEST_CASE_DIR="$sw/kf"; r=$?
  ok '[ "$r" = 0 ] && is 6 1 5 && ! grep -q "\[beta\] .*interrupt points (cached)" "$sw/out"' "a rerun killed in a case voids that case's older PASS"
  ( sr CTEST_CASE_DIR="$sw/ext" ISWEEP_SHARDS=1 TINY_HANG=beta ) & bg=$!
  i=0; while ! grep -q "	PASS	" "$sw/ext/tiny.tsv" 2>/dev/null && [ $i -lt 600 ]; do sleep 0.05; i=$((i + 1)); done
  sleep 0.3; pkill -KILL -f "^[^ ]*/${work##*/}/sweep/tiny( |\$)"; wait "$bg"; r=$?
  sr CTEST_CASE_DIR="$sw/ext" ISWEEP_SHARDS=1
  ok '[ "$r" != 0 ] && is 6 5 1' "shard killed from outside after the first PASS row: resume runs the rest"

  fork bad
  awk -F'\t' '{ latest[$6 FS $7] = $0 } END { for (k in latest) print latest[k] }' "$sw/c1/tiny.tsv" | grep . > "$sw/latest"
  awk 'BEGIN { FS = OFS = "\t" } NR == 1 { $(NF - 1) = $(NF - 1) "x" } { print }' "$sw/latest" > "$sw/bad/tiny.tsv"
  sr CTEST_CASE_DIR="$sw/bad"; r=$?
  ok '[ "$r" = 0 ] && is 6 1 5' "a PASS row whose crc no longer matches is not a pass"
  head -c "$(( $(wc -c < "$sw/latest") - 5 ))" "$sw/latest" > "$sw/bad/tiny.tsv"; sr CTEST_CASE_DIR="$sw/bad"; r=$?
  ok '[ "$r" = 0 ] && is 6 1 5' "a torn last row is not a pass"
  sr CTEST_CASE_DIR="$sw/bad"; r=$?
  ok '[ "$r" = 0 ] && is 6 0 6' "rows appended after a torn row are read"
  { cat "$sw/latest"; printf 'sc1\tPASS\n\0\0\0\nsc1\t\t\t\nsc1\tPASS\ttiny\trel\n\377\376 junk'; } > "$sw/bad/tiny.tsv"; sr CTEST_CASE_DIR="$sw/bad"; r=$?
  ok '[ "$r" = 0 ] && is 6 0 6' "NUL bytes, short rows and junk are ignored"
  : > "$sw/bad/tiny.tsv"; sr CTEST_CASE_DIR="$sw/bad"; r=$?
  ok '[ "$r" = 0 ] && is 6 6 0' "an empty ledger caches nothing"

  fork fl; sr CTEST_CASE_DIR="$sw/fl" CTEST_FRESH=1 TINY_FAIL=gamma; r=$?
  ok '[ "$r" != 0 ] && grep -q "unproven=" "$sw/out"' "a failing case fails the run"
  grep "	PASS	tiny	rel	[^	]*	i	gamma	" "$sw/c1/tiny.tsv" | tail -1 | sed 's/[0-9a-f]$/z/' >> "$sw/fl/tiny.tsv"
  sr CTEST_CASE_DIR="$sw/fl"; r=$?
  ok '[ "$r" = 0 ] && is 6 2 4' "failed cases rerun: an older or forged PASS does not outlive the FAIL"
  sr CTEST_CASE_DIR="$sw/nv" TINY_NOVERDICT=gamma; r=$?
  ok '[ "$r" != 0 ] && grep -q "FAIL: sweep-cases: 6 cases, 5 ran or were cached, 1 without a PASS" "$sw/out"' "a case that returns without a verdict fails the run"

  swb -DBETA_EXTRA='" s += 1;"'; sr; r=$?
  ok '[ "$r" = 0 ] && is 6 2 4' "an edited case reruns (interrupt and OOM); the others stay cached"
  swb
  sr CTEST_CASE_KEY=k2; r=$?
  ok '[ "$r" = 0 ] && is 6 6 0' "another target key reruns everything"
  for kv in OOM_POINTS=50 ISWEEP_MAX=5000 ISWEEP_NEW_SETTING=1 ASAN_OPTIONS=abort_on_error=1 DYNAJS_MALLOC_POOLS=1; do
    sr "$kv"; r=$?
    ok '[ "$r" = 0 ] && is 6 6 0' "changed setting $kv reruns everything"
  done
  sr; r=$?
  ok '[ "$r" = 0 ] && is 6 0 6' "back to the first settings: cached again"
  cp "$sw/tiny.c" "$sw/tiny2.c"; echo 'int tiny_unused;' >> "$sw/tiny2.c"; touch -t 200001010000 "$sw/tiny2.c"; SWSRC="$sw/tiny2.c" sr; r=$?
  ok '[ "$r" = 0 ] && is 6 6 0' "another test source content reruns everything"
  fork nw; touch "$sw/tiny2.c"; cp "$sw/nw/tiny.tsv" "$sw/nw.before"; SWSRC="$sw/tiny2.c" sr CTEST_CASE_DIR="$sw/nw"; r=$?
  ok '[ "$r" = 0 ] && grep -q "not keyed, inputs are newer" "$sw/out" && ! grep -q "(cached)" "$sw/out" && cmp -s "$sw/nw.before" "$sw/nw/tiny.tsv"' "an input newer than the binary: unkeyed, nothing read or written"

  sr CTEST_CASE_DIR="$sw/pm" ISWEEP_MAX=1; r=$?
  ok '[ "$r" = 0 ] && is 6 3 0 3 && grep -q "^SKIP: sweep-cases: 3 cases ran only partially" "$sw/out"' "a case stopped at max_n is partial"
  sr CTEST_CASE_DIR="$sw/pm" ISWEEP_MAX=1; r=$?
  ok '[ "$r" = 0 ] && is 6 0 3 3' "a partial case is never cached"
  sr CTEST_CASE_DIR="$sw/pn" ISWEEP_N=2; r=$?
  ok '[ "$r" = 0 ] && is 6 3 0 3' "ISWEEP_N is partial"
  sr CTEST_CASE_DIR="$sw/po" OOM_N=1; r=$?
  ok '[ "$r" = 0 ] && is 6 3 0 3' "OOM_N is partial"
  sr CTEST_CASE_DIR="$sw/pf" ISWEEP_NOFORK=1 TINY_OOM_ONLY=1; r=$?
  ok '[ "$r" = 0 ] && grep -q "^SKIP: sweep-cases: [1-9][0-9]* cases ran only partially" "$sw/out" && ! grep -q "(cached)" "$sw/out" && [ ! -e "$sw/pf/tiny.tsv" ]' "ISWEEP_NOFORK is partial and writes no ledger"
  sr CTEST_CASE_CALLER="ISWEEP_ONLY "; r=$?
  ok '[ "$r" = 0 ] && grep -q "^SKIP: sweep-cases: partial run, the caller set ISWEEP_ONLY" "$sw/out"' "caller-set limits mark the run partial"

  sr CTEST_CASE_DIR="$sw/q" TINY_QUIT=1; r=$?
  ok '[ "$r" != 0 ] && grep -q "FAIL: sweep-cases: 2 of 2 shards sent no usable report" "$sw/out"' "a shard that exits 0 without its report fails the run"
  fork late; sr CTEST_CASE_DIR="$sw/late" TINY_LATE=1; r=$?
  ok '[ "$r" != 0 ] && grep -q "voiding every cached case" "$sw/out"' "all cases passed but the shard failed: the ledger is voided"
  sr CTEST_CASE_DIR="$sw/late"; r=$?
  ok '[ "$r" = 0 ] && is 6 6 0' "after a void every case runs again"
  mkdir -p "$sw/dir/tiny.tsv"; sr CTEST_CASE_DIR="$sw/dir"; r1=$?; sr CTEST_CASE_DIR="$sw/dir"; r=$?
  ok '[ "$r1$r" = 00 ] && is 6 6 0 && grep -q "cannot use the ledger" "$sw/out"' "an unusable ledger path runs everything"
  mkdir -p "$sw/ro"; cp "$sw/c1/tiny.tsv" "$sw/ro/tiny.tsv"; chmod 444 "$sw/ro/tiny.tsv"; sr CTEST_CASE_DIR="$sw/ro"; r=$?; chmod 644 "$sw/ro/tiny.tsv"
  ok '[ "$r" = 0 ] && is 6 6 0' "a read-only ledger is not trusted"
  sr ISWEEP_SHARDS=0; r=$?
  ok '[ "$r" != 0 ] && grep -q "FAIL: sweep-shards: ISWEEP_SHARDS" "$sw/out"' "zero shards is a failure, not a pass"

  sr CTEST_CASE_DIR="$sw/own"; r=$?
  ok '[ "$r" = 0 ] && [ -s "$sw/own/tiny.shard0.out" ] && [ -s "$sw/own/tiny.shard1.out" ]' "keyed shard outputs live in the case dir, not beside the binary"
  sr CTEST_CASE_DIR="$sw/ctl" ISWEEP_SHARDS=1 TINY_CTLDIE=gamma; r=$?
  ok '[ "$r" != 0 ] && grep -q "tiny: control abort" "$sw/out" && grep -q "OOM control child killed by signal" "$sw/out"' "a keyed OOM control that dies leaves its stderr and signal in the log"
  fork nf; sr CTEST_CASE_DIR="$sw/nf" ISWEEP_SHARDS=1 ISWEEP_NOFORK=1 TINY_OOM_ONLY=1 TINY_FAIL=gamma; r=$?
  ok '[ "$r" != 0 ] && grep -q "FAIL: \[oom gamma\]" "$sw/out" && ! grep -q voiding "$sw/out" && ! grep -q DROP "$sw/nf/tiny.tsv"' "a failing NOFORK case does not void the ledger"
  sr CTEST_CASE_DIR="$sw/fs" CTEST_FRESH=1 CTEST_CASE_CALLER="ISWEEP_N " ISWEEP_N=1 TINY_FAIL=gamma; r=$?
  ok '[ "$r" != 0 ] && grep -q "FAIL" "$sw/out" && ! grep -q "^SKIP" "$sw/out"' "a failing partial run shows no SKIP line as its reason"

  if [ -z "${SWEEPCASE_NO_RUNSH:-}" ]; then
    ct="$sw/ct"; t=test-module-isweep
    cr(){ local d=$1; shift; ( cd "$root" && env -u CTEST_FRESH CTEST_LOGDIR="$d" DYNA_LOG="$sw/dlog" "$@" tests/ctest/run.sh $t ) >"$sw/out" 2>&1; }
    row(){ awk -F'\t' '{ v = $2 } END { print v }' "$1/ledger.tsv"; }
    cr "$ct"; r=$?
    ok '[ "$r" = 0 ] && [ "$(row "$ct")" = PASS ] && grep -qE "PASS +$t .*cases=[1-9][0-9]* fresh=[1-9][0-9]* cached=0 partial=0 unproven=0" "$sw/out"' "run.sh: fresh sweep, row PASS, case counts on the status line"
    mv "$ct/ledger.tsv" "$sw/ct.row"; mv "$ct/keyv2.tsv" "$sw/ct.row2"; mv "$ct/deps" "$sw/ct.deps"; cr "$ct"; r=$?
    ok '[ "$r" = 0 ] && [ "$(row "$ct")" = PASS ] && grep -qE "PASS +$t .*fresh=0 cached=[1-9][0-9]* partial=0 unproven=0" "$sw/out"' "run.sh: without the target row the cases are cached"
    drop(){ rm -f "$ct/ledger.tsv" "$ct/keyv2.tsv"; }
    drop; cr "$ct"; r1=$?; drop; cr "$ct"; r=$?
    ok '[ "$r1$r" = 00 ] && grep -qE "PASS +$t .*fresh=0 cached=[1-9][0-9]* partial=0 unproven=0" "$sw/out"' "run.sh: with a record kept, the cases of one run are cached for the next"
    cr "$sw/ct2" ISWEEP_ONLY=cycle; r=$?
    ok '[ "$r" = 0 ] && [ "$(row "$sw/ct2")" = PART ] && grep -q "skipped-parts=" "$sw/out"' "run.sh: a caller-limited sweep is stored PART, never PASS"
  fi
fi

if want ctkeng; then
  echo "== ctest keys of an engine-linking target: an edit in an executed engine function reruns it (copy of the tree)"
  tc="$work/tree"; mkdir -p "$tc/.obj"
  for p in src tests tools third_party build.sh repl.js dynajs libdynajs.a; do [ -e "$root/$p" ] || continue; cp -c -R -p "$root/$p" "$tc/" 2>/dev/null || cp -R -p "$root/$p" "$tc/"; done
  for p in release repl_src.inc; do cp -c -R -p "$root/.obj/$p" "$tc/.obj/" 2>/dev/null || cp -R -p "$root/.obj/$p" "$tc/.obj/"; done
  git -C "$tc" init -q
  t=test-bc-read-safety; w="$tc/src/serialize/bc_write.inc.c"
  eng(){ ( cd "$tc" && env -u CTEST_FRESH CTEST_LOGDIR="$tc/ct" DYNA_LOG="$work/ck.dlog" tests/ctest/run.sh "$@" ) 2>>"$work/eng.err"; }
  eng $t > "$work/eng.log" 2>&1
  ok 'grep -qE "PASS +$t .*key2=k4-" "$work/eng.log" && grep -qx JS_WriteObject2 "$tc/ct/deps/$t.names"' "the measured names of an engine target hold the engine functions it ran"
  k=$(eng --key $t | cut -f2)
  gawk -i inplace '{ print } /^uint8_t\* JS_WriteObject2\(/ { at = 1 } at && /^\{$/ { print "    (void)0;"; at = 0 }' "$w"
  m=$(eng --key $t | cut -f2)
  ok '[ "$(grep -c "^    (void)0;\$" "$w")" = 1 ] && case $k in k4-*) true ;; *) false ;; esac && [ "$m" != "$k" ]' "an edit inside an executed engine function moves the key"
fi

if want log; then
  echo "== DYNA_LOG + ledger"
  rm -f "$work/ledger.tsv"
  rt "$work/cwd" RUN_SUITE_LEDGER="$work/ledger.tsv" RUN_SUITE_BIN_HASH=feedbeef0001 RUN_SUITE_TAG=stest DEV_JOBS=2 "$RUNNER" "$work/ok1.js" "$work/exits1.js" >"$work/log.log" 2>&1
  ok 'grep -qE "^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3}	stest	START	$work/ok1.js" "$work/test.log"' "DYNA_LOG START line (timestamp, tag, item)"
  ok 'grep -qE "	stest	END	$work/ok1.js	PASS	[0-9.]+s$" "$work/test.log" && grep -qE "	stest	END	$work/exits1.js	FAIL rc=1" "$work/test.log"' "DYNA_LOG END lines with result and secs"
  ok 'grep -qE "	stest	RUN	2 suites" "$work/test.log"' "DYNA_LOG RUN line"
  ok 'awk -F"\t" -v f="$work/exits1.js" -v b="$(git hash-object "$work/exits1.js")" "\$1==f && \$2==1 && \$4==b && \$5==\"feedbeef0001\" && NF==8 {ok=1} END {exit !ok}" "$work/ledger.tsv" && [ "$(wc -l < "$work/ledger.tsv" | tr -d " ")" = 2 ]' "ledger rows: suite rc secs blob bin_hash epoch skips whole"
fi

echo
if [ "$fail" = 0 ]; then echo "runner-selftest: all rules proven"; exit 0; fi
echo "runner-selftest: FAILED -- $fail rule(s) not proven"
exit 1
