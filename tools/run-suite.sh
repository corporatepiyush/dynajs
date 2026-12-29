#!/usr/bin/env bash
# tools/run-suite.sh SUITE OUT -- run one JS suite the way every runner does; exit = verdict (0 pass).
# tools/run-suite.sh --classify FILE... -- print "wave<TAB>file": excl (serial), db (port slot), net (narrow wave), par.
# tools/run-suite.sh --skips LOG -- print "N WHOLE": skipped cases or parts in LOG, and 1 when the whole item was skipped.
# tools/run-suite.sh --totals LEDGER BIN_HASH OUTDIR < suite-list -- totals over the latest ledger rows (cached ones too).
# tools/run-suite.sh --keys < suite-list -- print "suite<TAB>key": its git blob, plus "+DATA" (hash of every file under
#   ${DYNA_UGC:-.agent-work/ugc}) for a suite that names that data directory, plus "+cHASH" of the tests/corpus files and
#   directories that the suite, or a tests/lib file it imports, names (tests/corpus/X or ../corpus/X).
# tools/run-suite.sh --due LEDGER BIN_HASH < suite-list -- print the suites with no cached pass (rc 0 on that key and
#   BIN_HASH); a row that skipped whole is never one.
# Skip convention (suites, ctests, static checks): a line "[label: [word ]]SKIP ..." is one skipped case or part; a summary
#   "... passed/failed/checks/cases/runs ... K skipped" counts K; N = the larger of the two. WHOLE: a skip line holding
#   ALL-SKIP, or a summary "0 passed|assertions|checks, 0 failed|failures, K skipped". A skip is never a pass in totals; the exit code is unchanged.
# Header (first 3 lines): "// flags: ...", "// timeout: N" (wall s, default DEV_SUITE_TIMEOUT=120, times DEV_SUITE_TIME_SCALE);
#   first 10 lines: "// slots: N" (tools/test-slot.sh cap weight). Any line "// solo: REASON" = excl wave.
# CPU bound: DEV_SUITE_CPU_TIMEOUT (s, capped at the wall bound; "none" = wall bound only), default half the wall bound.
# DB suites (DB_RE) hold a port slot k: DYNA_TEST_PG_PORT=RUN_SUITE_PG_BASE+k (55500), DYNA_TEST_REDIS_PORT=RUN_SUITE_REDIS_BASE+k
#   (56500), k < RUN_SUITE_DB_SLOTS (24; 0 = no slots, shared default server); pool RUN_SUITE_SLOT_DIR
#   (<repo>/.agent-work/test-slots); a slot whose port already listens is skipped; a listener left on it is killed (LEAK).
# Env out: TMPDIR = private dir under RUN_SUITE_TMP (or TMPDIR), DYNA_TEST_SERVICES_REQUIRED (preset kept, else 1),
#   DYNA_TEST_PG_TEMPLATE (preset kept, else <repo>/.obj/pg-template). Verdict: nonzero exit, a line starting FAIL,
#   blackbox without "all tests passed|ALL-SKIP", 124/125 = external bound (tools/bounded-run.sh).
# Optional: RUN_SUITE_VERDICT=FILE gets "KIND SECS SLOT SKIPS WHOLE"; RUN_SUITE_LEDGER=FILE + RUN_SUITE_BIN_HASH append
#   "suite rc secs blob bin_hash epoch skips whole"; DYNA_LOG (<repo>/.agent-work/test.log when .agent-work exists) gets
#   START/END/LEAK lines tagged RUN_SUITE_TAG (run-suite).
set -u
export LC_NUMERIC=C
RS_HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
RS_ROOT=$(cd "$RS_HERE/.." && pwd)
[ -n "${EXCL_RE:-}" ] || EXCL_RE='(test_http_pentest|test_net_pentest|test_http_hardening|^//[[:space:]]*solo:)'
[ -n "${DB_RE:-}" ] || DB_RE='(ensure(Postgres|Redis)|services_hold)'
[ -n "${NET_RE:-}" ] || NET_RE='(PostgreSQL|Redis|SQLite|TCPServer|HTTPServer|HTTPServerAsync|DNSServer|test_http_params|test_http_pentest|test_net_pentest|test_http_proxy|test_http_hardening|test_client_tls|test_onconnect_hook|^//[[:space:]]*solo:)'

if [ "${1:-}" = --classify ]; then
  shift
  [ $# -gt 0 ] || exit 0
  declare -A ex=() db=() net=()
  while IFS= read -r f; do ex[$f]=1; done < <(grep -lE "$EXCL_RE" "$@" 2>/dev/null)
  while IFS= read -r f; do db[$f]=1; done < <(grep -lE "$DB_RE" "$@" 2>/dev/null)
  while IFS= read -r f; do net[$f]=1; done < <(grep -lE "$NET_RE" "$@" 2>/dev/null)
  for f in "$@"; do
    if [ -n "${ex[$f]:-}" ]; then w=excl; elif [ -n "${db[$f]:-}" ]; then w=db; elif [ -n "${net[$f]:-}" ]; then w=net; else w=par; fi
    printf '%s\t%s\n' "$w" "$f"
  done
  exit 0
fi

skip_count(){
  awk '
    /^[[:space:]]*(ok|PASS|FAILED|FAIL)([[:space:]:]|$)/ { next }
    /(^|: )0 (passed|assertions|checks), 0 (failed|failures), [1-9][0-9]* (SKIPPED|skipped)/ { whole = 1 }
    /(passed|failed|failures|checks|assertions|cases|runs|calls)/ && /[0-9]+ (modules |files )?([Ss]kipped|SKIPPED)/ {
      s = $0; m = 0
      while (match(s, /[0-9]+ (modules |files )?([Ss]kipped|SKIPPED)/)) { v = substr(s, RSTART, RLENGTH) + 0; if (v > m) m = v; s = substr(s, RSTART + RLENGTH) }
      sum += m; next
    }
    /^[[:space:]]*SKIP(PED)?([:( \t]|$)/ || /^[^:]*: +([A-Za-z0-9_-]+ +)?SKIP(PED)?([:( \t]|$)/ ||
    /^[[:space:]]*-- .*SKIP($| \()/ || /  SKIP +\(not in this build\)/ ||
    /skipped( *\(|:|$)|skipped\)$|(check|checks|section|test) skipped|cases are skipped|: skipping |^[[:space:]]*skip:/ {
      lines++; if (index($0, "ALL-SKIP")) whole = 1
    }
    END { n = sum > lines ? sum : lines; if (whole && !n) n = 1; printf "%d %d\n", n, whole }' "$1" 2>/dev/null || echo "0 0"
}
data_key(){
  local d=${DYNA_UGC:-.agent-work/ugc}
  { [ -d "$d" ] && ( cd "$d" && find -L . -type f -print0 | LC_ALL=C sort -z | xargs -0 shasum ); } | shasum | cut -c1-12
}
corpus_key(){
  local f=$1 d=. lib p refs files=("$1")
  case $f in */*) d=${f%/*} ;; esac
  for lib in $(grep -ohE '\.\./lib/[A-Za-z0-9_.-]+\.js' "$f" 2>/dev/null); do [ ! -f "$d/$lib" ] || files+=("$d/$lib"); done
  refs=$(grep -ohE '(tests/|\.\./)corpus(/[A-Za-z0-9_.-]+)*' "${files[@]}" 2>/dev/null | LC_ALL=C sort -u)
  [ -n "$refs" ] || return 0
  printf '%s\n' "$refs" | while IFS= read -r p; do
    while [[ $p == *. ]]; do p=${p%.}; done
    case $p in ../*) p=$d/$p ;; esac
    if [ -e "$p" ]; then find -L "$p" -type f -print0 | LC_ALL=C sort -z | xargs -0 shasum; else printf 'absent %s\n' "$p"; fi
  done | shasum | cut -c1-12
}
keys(){
  local list data corp dk="" pat='(tests/|\.\./)corpus' l f h
  list=$(grep . || true)
  [ -n "$list" ] || return 0
  for l in $(printf '%s\n' "$list" | sed -n 's|/[^/]*$||p' | LC_ALL=C sort -u |
      while IFS= read -r f; do printf '%s\n' "$f"/../lib/*.js; done | tr '\n' '\0' | xargs -0 grep -lE "$pat" 2>/dev/null); do pat="$pat|\\.\\./lib/${l##*/}"; done
  corp=$(printf '%s\n' "$list" | tr '\n' '\0' | xargs -0 grep -lE "$pat" 2>/dev/null | while IFS= read -r f; do
    h=$(corpus_key "$f"); [ -z "$h" ] || printf '%s\t%s\n' "$f" "$h"; done)
  data=$(printf '%s\n' "$list" | tr '\n' '\0' | xargs -0 grep -lE 'DYNA_UGC|\.agent-work/ugc' 2>/dev/null)
  [ -z "$data" ] || dk=$(data_key)
  printf '%s\n' "$list" | git hash-object --stdin-paths | paste <(printf '%s\n' "$list") - |
    awk -F'\t' -v OFS='\t' -v K="$dk" 'FILENAME == ARGV[1] { d[$0] = 1; next } FILENAME == ARGV[2] { c[$1] = $2; next }
      { v = ($1 in d) ? $2 "+" K : $2; print $1, ($1 in c) ? v "+c" c[$1] : v }' <(printf '%s\n' "$data") <(printf '%s\n' "$corp") -
}
if [ "${1:-}" = --keys ]; then
  keys
  exit
fi
if [ "${1:-}" = --due ]; then
  [ $# -eq 3 ] && [ -f "$2" ] || { echo "usage: tools/run-suite.sh --due LEDGER BIN_HASH < suite-list" >&2; exit 2; }
  keys | awk -F'\t' -v H="$3" 'FILENAME == ARGV[1] { rc[$1] = $2; b[$1] = $4; h[$1] = $5; w[$1] = $8; next }
    !($1 in rc) || rc[$1] != "0" || b[$1] != $2 || h[$1] != H || w[$1] == "1" { print $1 }' "$2" -
  exit
fi
if [ "${1:-}" = --skips ]; then
  [ $# -eq 2 ] && [ -f "$2" ] || { echo "usage: tools/run-suite.sh --skips LOG" >&2; exit 2; }
  skip_count "$2"
  exit 0
fi
if [ "${1:-}" = --totals ]; then
  [ $# -eq 4 ] && [ -f "$2" ] || { echo "usage: tools/run-suite.sh --totals LEDGER BIN_HASH OUTDIR < suite-list" >&2; exit 2; }
  list=$(grep . || true)
  [ -n "$list" ] || { echo "totals: 0 suites"; exit 0; }
  rows=$(printf '%s\n' "$list" | keys |
    awk -F'\t' -v H="$3" 'FILENAME == ARGV[1] { rc[$1] = $2; b[$1] = $4; h[$1] = $5; n[$1] = $7; w[$1] = $8; next }
      { if (!($1 in rc) || b[$1] != $2 || (H != "" && h[$1] != H)) print "norun\t0\t0\t" $1
        else if (rc[$1] != "0") print "fail\t0\t0\t" $1
        else print "pass\t" (n[$1] == "" ? "?" : n[$1]) "\t" (w[$1] == "" ? "?" : w[$1]) "\t" $1 }' "$2" -)
  rows=$(while IFS=$'\t' read -r st n w t; do
      if [ "$n" = '?' ]; then
        o="$4/$(printf '%s' "$t" | tr / _).log"
        [ -f "$o" ] && read -r n w < <(skip_count "$o")
      fi
      printf '%s\t%s\t%s\t%s\n' "$st" "$n" "$w" "$t"
    done <<< "$rows")
  awk -F'\t' '
    { total++ }
    $1 == "norun" { nr++; next }
    $1 == "fail" { f++; next }
    $3 == "1" { s++; whole[s] = $4; next }
    { p++ }
    $2 == "?" { u++; next }
    $2 + 0 > 0 { m++; k += $2; part[m] = $2 " in " $4 }
    END {
      printf "totals: %d suites: %d passed, %d SKIPPED whole (not passes), %d failed, %d without a current result", total, p, s, f, nr
      printf "; %d skipped cases or parts in %d of the passed", k, m
      if (u) printf "; %d passed with skip count unknown", u
      printf "\n"
      for (i = 1; i <= s; i++) print "  SKIP whole  " whole[i]
      for (i = 1; i <= m; i++) print "  SKIP part   " part[i]
    }' <<< "$rows"
  exit 0
fi

[ $# -eq 2 ] || { echo "usage: tools/run-suite.sh SUITE OUT | --classify FILE... | --skips LOG | --totals LEDGER BIN_HASH OUTDIR | --keys | --due LEDGER BIN_HASH" >&2; exit 2; }
f=$1 out=$2
[ -f "$f" ] || { echo "FAIL: test file $f not found" >&2; exit 2; }
DYNAJS=${DYNAJS:-./dynajs}
TAG=${RUN_SUITE_TAG:-run-suite}
if [ -z "${DYNA_LOG+x}" ] && [ -d "$RS_ROOT/.agent-work" ]; then DYNA_LOG=$RS_ROOT/.agent-work/test.log; fi
export DYNA_LOG=${DYNA_LOG:-}
export DYNA_TEST_SERVICES_REQUIRED=${DYNA_TEST_SERVICES_REQUIRED-1}
export DYNA_TEST_PG_TEMPLATE=${DYNA_TEST_PG_TEMPLATE-$RS_ROOT/.obj/pg-template}

now_us(){ if [ -n "${EPOCHREALTIME:-}" ]; then NOW_US=${EPOCHREALTIME//[.,]/}; else NOW_US=$(( $(date +%s) * 1000000 )); fi; }
secs_of(){ local d=$(( ($2 - $1 + 500) / 1000 )); printf '%d.%03d' $((d / 1000)) $((d % 1000)); }
dlog(){
  [ -n "$DYNA_LOG" ] || return 0
  local IFS=$'\t' ms
  now_us; ms=$(( NOW_US / 1000 % 1000 ))
  printf '%(%Y-%m-%d %H:%M:%S)T.%03d\t%s\n' $(( NOW_US / 1000000 )) "$ms" "$*" >> "$DYNA_LOG" 2>/dev/null
}
port_pids(){
  if command -v lsof >/dev/null 2>&1; then lsof -nP -tiTCP:"$1" -sTCP:LISTEN 2>/dev/null
  elif command -v ss >/dev/null 2>&1; then ss -Hltnp "sport = :$1" 2>/dev/null | grep -oE 'pid=[0-9]+' | cut -d= -f2
  elif command -v fuser >/dev/null 2>&1; then fuser -n tcp "$1" 2>/dev/null | tr -s ' \t' '\n' | grep -E '^[0-9]+$'
  fi | sort -u | tr '\n' ' ' | sed 's/ $//'
}

flags="" tmo=${DEV_SUITE_TIMEOUT:-120} slots=1 i=0 line="" tline=0 misplaced=0 got_flags=0
while [ "$i" -lt 10 ] && IFS= read -r line; do
  i=$((i + 1))
  if [ "$i" -le 3 ]; then
    if [ "$got_flags" = 0 ] && [[ $line =~ ^//\ *flags:(.*)$ ]]; then flags=${BASH_REMATCH[1]}; got_flags=1; fi
    if [ "$tline" = 0 ] && [[ $line =~ ^//[[:space:]]*timeout:[[:space:]]*(.*)$ ]]; then
      tline=$i
      case ${BASH_REMATCH[1]} in
        ''|*[!0-9]*) echo "WARNING: $f:$i: malformed '// timeout: ${BASH_REMATCH[1]}'; the ${tmo}s default bound applies" >&2 ;;
        *) tmo=${BASH_REMATCH[1]} ;;
      esac
    fi
  elif [ "$tline" = 0 ] && [ "$misplaced" = 0 ] && [[ $line =~ ^//[[:space:]]*timeout: ]]; then
    misplaced=$i
  fi
  if [[ $line =~ ^//[[:space:]]*slots:[[:space:]]*(.*)$ ]]; then
    case ${BASH_REMATCH[1]} in
      ''|*[!0-9]*|0) echo "WARNING: $f:$i: malformed '// slots: ${BASH_REMATCH[1]}'; taking 1 slot" >&2 ;;
      *) slots=${BASH_REMATCH[1]} ;;
    esac
  fi
done < "$f"
[ "$misplaced" != 0 ] && echo "WARNING: $f:$misplaced: '// timeout:' is read only from the first 3 lines; the ${tmo}s default bound applies" >&2
case $f in
  tests/blackbox/*|*/tests/blackbox/*) flags=""; bb=1 ;;
  *) bb=0 ;;
esac
scale=${DEV_SUITE_TIME_SCALE:-1}
case $scale in ''|*[!0-9]*|0) echo "FAIL: DEV_SUITE_TIME_SCALE must be a positive integer (got '$scale')" >&2; exit 2 ;; esac
tmo=$(( tmo * scale ))
case ${DEV_SUITE_CPU_TIMEOUT:-} in
  none) cpu=$(( tmo * 1000 )) ;;
  '') cpu=$(( tmo / 2 )) ;;
  *[!0-9]*) echo "FAIL: DEV_SUITE_CPU_TIMEOUT must be a positive integer or none (got '$DEV_SUITE_CPU_TIMEOUT')" >&2; exit 2 ;;
  *) cpu=$(( DEV_SUITE_CPU_TIMEOUT * scale )); [ "$cpu" -gt "$tmo" ] && cpu=$tmo ;;
esac
[ "$cpu" -lt 1 ] && cpu=1

SLOTDIR=${RUN_SUITE_SLOT_DIR:-$RS_ROOT/.agent-work/test-slots}
NSLOTS=${RUN_SUITE_DB_SLOTS:-24}
PGB=${RUN_SUITE_PG_BASE:-55500} RDB=${RUN_SUITE_REDIS_BASE:-56500}
k="" busy=""
slot_release(){
  local b
  for b in $busy; do rm -rf "$SLOTDIR/$b"; done; busy=""
  [ -n "$k" ] || return 0
  local p pids
  for p in $((PGB + k)) $((RDB + k)); do
    pids=$(port_pids "$p")
    if [ -n "$pids" ]; then
      echo "$(date +%T) LEAK $f left a server on :$p (pid $pids); killed" >&2
      dlog "$TAG" LEAK "$f" ":$p pid $pids"
      kill $pids 2>/dev/null; sleep 0.2; kill -9 $pids 2>/dev/null
    fi
  done
  rm -rf "$SLOTDIR/$k"; k=""
}
slot_claim(){
  local j o o2 rl ro
  mkdir -p "$SLOTDIR" || return 1
  while :; do
    for ((j = 0; j < NSLOTS; j++)); do
      if ( set -C; echo $$ > "$SLOTDIR/$j" ) 2>/dev/null; then
        if [ -n "$(port_pids $((PGB + j)))$(port_pids $((RDB + j)))" ]; then busy="$busy $j"; continue; fi
        k=$j; return 0
      fi
      o=$(cat "$SLOTDIR/$j" 2>/dev/null)
      if { [ -n "$o" ] && ! kill -0 "$o" 2>/dev/null; } || { [ -z "$o" ] && [ -n "$(find "$SLOTDIR/$j" -maxdepth 0 -mmin +1 2>/dev/null)" ]; }; then
        rl="$SLOTDIR/.reclaim.$j"
        if ( set -C; echo $$ > "$rl" ) 2>/dev/null; then
          o2=$(cat "$SLOTDIR/$j" 2>/dev/null)
          if [ "$o2" = "$o" ] && { { [ -n "$o2" ] && ! kill -0 "$o2" 2>/dev/null; } || { [ -z "$o2" ] && [ -n "$(find "$SLOTDIR/$j" -maxdepth 0 -mmin +1 2>/dev/null)" ]; }; }; then
            rm -rf "$SLOTDIR/$j" 2>/dev/null
          fi
          rm -f "$rl" 2>/dev/null
        else
          ro=$(cat "$rl" 2>/dev/null)
          if [ -n "$ro" ] && ! kill -0 "$ro" 2>/dev/null; then rm -f "$rl" 2>/dev/null; fi
        fi
      fi
    done
    local b; for b in $busy; do rm -rf "$SLOTDIR/$b"; done; busy=""
    sleep 0.05
  done
}
tmp="" child=""
cleanup(){ slot_release; [ -n "$tmp" ] && find "$tmp" -depth -delete 2>/dev/null; tmp=""; }
stop(){ [ -n "$child" ] && { kill -TERM "$child" 2>/dev/null; wait "$child" 2>/dev/null; }; cleanup; exit "$1"; }
trap 'stop 143' TERM
trap 'stop 130' INT
trap 'stop 129' HUP

penv=()
if [ "$NSLOTS" -gt 0 ] && grep -qE "$DB_RE" "$f"; then
  slot_claim || { echo "FAIL: cannot create the port-slot pool $SLOTDIR" >&2; exit 2; }
  penv=(DYNA_TEST_PG_PORT=$((PGB + k)) DYNA_TEST_REDIS_PORT=$((RDB + k)))
fi
base=${RUN_SUITE_TMP:-${TMPDIR:-/tmp}}
tmp=$(mktemp -d "$base/XXXXXX") || { cleanup; echo "FAIL: mktemp under $base" >&2; exit 2; }
mark="$tmp.bounded"
dlog "$TAG" START "$f" "${k:+slot $k}"
key=$(printf '%s\n' "$f" | keys | cut -f2)
now_us; t0=$NOW_US
printf '== %s START %s\n' "$(date '+%F %T')" "$f" > "$out"
# shellcheck disable=SC2086
env TMPDIR="$tmp" BOUNDED_RUN_MARKER="$mark" ${penv[@]+"${penv[@]}"} "$RS_HERE/test-slot.sh" -n "$slots" -- \
  "$RS_HERE/bounded-run.sh" "$tmo" "$cpu" "$f" -- $DYNAJS ${EXTRA_ARGS:-} $flags "$f" </dev/null >>"$out" 2>&1 &
child=$!
wait "$child"
rc=$?
child=""
now_us; t1=$NOW_US
slot=$k
cleanup
kind=PASS
if [ "$rc" = 124 ] || [ "$rc" = 125 ]; then
  if [ -f "$mark" ]; then kind=TIMEOUT; else kind=OWN; fi
elif [ "$rc" != 0 ]; then kind=FAIL
elif grep -qE '^[[:space:]]*FAIL([: ]|$)' "$out"; then rc=1; kind=PRINTED
elif [ "$bb" = 1 ] && ! grep -qE 'all tests passed|ALL-SKIP' "$out"; then rc=1; kind=BLACKBOX
fi
rm -f "$mark"
secs=$(secs_of "$t0" "$t1")
read -r nskip whole < <(skip_count "$out")
printf '== %s END %s %s rc=%s %ss\n' "$(date '+%F %T')" "$f" "$kind" "$rc" "$secs" >> "$out"
[ -n "${RUN_SUITE_VERDICT:-}" ] && printf '%s %s %s %s %s\n' "$kind" "$secs" "${slot:--}" "$nskip" "$whole" > "$RUN_SUITE_VERDICT"
if [ -n "${RUN_SUITE_LEDGER:-}" ]; then
  printf '%s\t%s\t%.2f\t%s\t%s\t%s\t%s\t%s\n' "$f" "$rc" "$secs" "$key" "${RUN_SUITE_BIN_HASH:-}" $(( t0 / 1000000 )) "$nskip" "$whole" >> "$RUN_SUITE_LEDGER"
fi
res="FAIL rc=$rc $kind"
if [ "$rc" = 0 ]; then res=PASS; [ "$whole" = 1 ] && res=SKIP; fi
dlog "$TAG" END "$f" "$res" "${secs}s$([ "$nskip" = 0 ] || printf '\tskipped=%s' "$nskip")"
exit "$rc"
