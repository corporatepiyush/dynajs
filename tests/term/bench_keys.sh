#!/usr/bin/env dash
# tests/term/bench_keys.sh [c|js|all] -- CPU and memory benchmarks of dyna:term keys (rule 11): the C decoder/encoders
# (bench_keys_core.c) against the memchr/memcpy floor, a naive byte-switch model and vtparse, then the JS binding (bench_keys.js).
# One text table per run on stdout; start and end are timestamped. Run on the host (never in Docker, rule 9).
cd "$(dirname "$0")/../.." || exit 1
ts() { date '+%Y-%m-%d %H:%M:%S'; }
what=${1:-all}
echo "$(ts) START bench_keys $what"
if [ "$what" = c ] || [ "$what" = all ]; then
  mkdir -p .obj
  clang -O2 -std=c17 -funsigned-char -Isrc/core -o .obj/bench_keys_core tests/term/bench_keys_core.c src/core/termkeys/*.c src/core/vtparse/vtparse.c -lm || exit 1
  for k in 0 1 2 3 4 5; do ./.obj/bench_keys_core sweep $k; done
  for k in 0 1 2 5; do ./.obj/bench_keys_core byte $k; done
  ./.obj/bench_keys_core state
  ./.obj/bench_keys_core big
  ./.obj/bench_keys_core enc
  for k in 0 1 2 3 4 5; do ./.obj/bench_keys_core gb $k; done
  for k in 1 5; do ./.obj/bench_keys_core growth $k; done
fi
if [ "$what" = js ] || [ "$what" = all ]; then
  for ph in sweep calls stream paste growth; do BENCH_ONLY=$ph ./dynajs tests/term/bench_keys.js; done
fi
echo "$(ts) END bench_keys $what"
