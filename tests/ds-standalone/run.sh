#!/usr/bin/env bash
# tests/ds-standalone/run.sh [load] -- every changed src/core/ds structure built with nothing but the core and a
# C17 compiler (the exact command below), then again under ASan+UBSan; the san (and -O2) core objects are compiled
# once and linked per test, at most DS_SA_JOBS (default 4) jobs at a time. nm proves the core objects keep no writable
# globals and ds-lru.o reads no clock of its own (dyn_ds_set_allocator's hooks in ds-alloc.o and the hash seed in
# ds-common.o are the named exceptions). "load" adds the -O2 sweep N=64..1M (ns/op, bytes/entry, peak RSS).
set -u
cd "$(dirname "$0")/../.." || exit 1
CC="${CC:-cc} -ffp-contract=off"
OUT=${DS_SA_OUT:-.obj/ds-standalone}
JOBS=${DS_SA_JOBS:-4}
mkdir -p "$OUT/o" "$OUT/san" "$OUT/o2"
TESTS="flat deque ring list heap mmheap iheap xarray lru typed uf fenwick segtree bitset roaring sketch quant omap"
CORE="ds-flat ds-deque ds-circular-buffer ds-list ds-heap ds-min-max-heap ds-indexed-heap ds-xarray ds-lru ds-typed ds-union-find ds-fenwick ds-segment-tree ds-bitset ds-roaring-bitmap ds-bloom-filter ds-cuckoo-filter ds-count-min-sketch ds-hyperloglog ds-tdigest ds-topk ds-omap"
SANF="-std=c17 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -Wall -Wextra -Werror"
O2F="-std=c17 -O2 -Wall -Wextra -Werror"
[ "${1:-}" = load ] && export LOAD=1
throttle() { while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; done; }
objs() {
  local dir=$1 flags=$2 f fail=0
  for f in src/core/ds/*.c; do
    throttle
    $CC $flags -Isrc/core/ds -c "$f" -o "$dir/$(basename "$f" .c).o" &
  done
  wait || fail=1
  for f in src/core/ds/*.c; do [ -f "$dir/$(basename "$f" .c).o" ] || fail=1; done
  return $fail
}
one() {
  local x=$1 t0=$EPOCHREALTIME
  $CC -std=c17 -Wall -Wextra -Werror -Isrc/core/ds src/core/ds/*.c "tests/ds-standalone/$x.c" -o "$OUT/$x" || { echo "FAIL build $x"; return 1; }
  "$OUT/$x" > "$OUT/$x.log" 2>&1 || { echo "FAIL run $x"; tail -20 "$OUT/$x.log"; return 1; }
  $CC $SANF -Isrc/core/ds "$OUT"/san/*.o "tests/ds-standalone/$x.c" -o "$OUT/$x-san" || { echo "FAIL san build $x"; return 1; }
  "$OUT/$x-san" > "$OUT/$x-san.log" 2>&1 || { echo "FAIL san run $x"; tail -20 "$OUT/$x-san.log"; return 1; }
  if [ "${LOAD:-0}" = 1 ] && [ "$x" != typed ]; then
    $CC $O2F -Isrc/core/ds "$OUT"/o2/*.o "tests/ds-standalone/$x.c" -o "$OUT/$x-o2" || { echo "FAIL o2 build $x"; return 1; }
    "$OUT/$x-o2" load > "$OUT/$x-load.log" 2>&1 || { echo "FAIL load $x"; tail -20 "$OUT/$x-load.log"; return 1; }
  fi
  printf 'ds-standalone %s ok: %s (secs %s)\n' "$x" "$(tail -1 "$OUT/$x-san.log")" "$(echo "$EPOCHREALTIME - $t0" | bc)"
}
fail=0
rm -f "$OUT"/san/*.o "$OUT"/o2/*.o
objs "$OUT/san" "$SANF" || { echo "FAIL san core objects"; fail=1; }
if [ "${LOAD:-0}" = 1 ]; then objs "$OUT/o2" "$O2F" || { echo "FAIL o2 core objects"; fail=1; }; fi
if [ $fail = 0 ]; then
  for x in $TESTS; do throttle; one "$x" > "$OUT/$x.result" 2>&1 & done
  wait
  for x in $TESTS; do cat "$OUT/$x.result"; grep -q ' ok: ' "$OUT/$x.result" || fail=1; done
fi
for c in $CORE; do
  $CC -std=c17 -O2 -c -Isrc/core/ds "src/core/ds/$c.c" -o "$OUT/o/$c.o" || { echo "FAIL compile $c"; fail=1; continue; }
  g=$(nm "$OUT/o/$c.o" | awk '$2 ~ /^[bBdDcC]$/ {print $3}')
  if [ -n "$g" ]; then echo "FAIL global state in $c: $g"; fail=1; else echo "nm $c: no writable globals"; fi
done
u=$(nm -u "$OUT/o/ds-lru.o" | grep -iE 'clock|time|gettimeofday|mach_absolute' || true)
if [ -n "$u" ]; then echo "FAIL ds-lru.o reads a clock: $u"; fail=1; else echo "nm -u ds-lru: no clock or time symbol"; fi
if [ "${LOAD:-0}" = 1 ]; then for x in $TESTS; do [ -f "$OUT/$x-load.log" ] && grep '^  load' "$OUT/$x-load.log"; done; fi
[ $fail = 0 ] && echo "ds-standalone: PASS" || echo "ds-standalone: FAIL"
exit $fail
