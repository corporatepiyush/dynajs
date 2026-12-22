#!/usr/bin/env dash
# tests/args/bench.sh [c|js|all] -- CPU and memory benchmarks of core/args and dyna:args (rule 11): the C core against libc getopt_long
# over an option-count sweep (16..65536) and an argument-count sweep (16..1M), then the JS binding against node util.parseArgs when node is installed.
# Every row is one process, so peak RSS is attributable; growth rows repeat a parse to show the plateau. Host only (rule 9).
cd "$(dirname "$0")/../.." || exit 1
ts() { date '+%Y-%m-%d %H:%M:%S'; }
what=${1:-all}
echo "$(ts) START bench $what"
if [ "$what" = c ] || [ "$what" = all ]; then
  mkdir -p .obj
  clang -O2 -std=gnu17 -funsigned-char -Isrc/core -Isrc -o .obj/bench_args_core tests/args/bench_args_core.c src/core/args/*.c src/core/unicode-width/*.c -lm || exit 1
  echo "mode           N         ms  ns/item    rss_kb  bytes/item"
  for n in 16 256 4096 16384 65536; do ./.obj/bench_args_core spec $n; done
  for n in 16 256 4096 16384 65536; do ./.obj/bench_args_core parse $n; done
  for n in 16 256 4096 16384; do ./.obj/bench_args_core getopt $n; done
  for n in 16 256 4096 65536 1048576; do ./.obj/bench_args_core pos $n; done
  for n in 16 256 4096 65536; do ./.obj/bench_args_core help $n; done
  for n in 16 256 4096 65536; do ./.obj/bench_args_core comp $n; done
  ./.obj/bench_args_core growth 256 2000
  ./.obj/bench_args_core growth 256 20000
  ./.obj/bench_args_core growth 256 200000
fi
if [ "$what" = js ] || [ "$what" = all ]; then
  echo "impl    mode           N         ms    ns/item    rss_kb  bytes/item"
  for n in 16 256 4096 16384 65536; do ./dynajs tests/args/bench_args.js build $n; done
  for n in 16 256 4096 16384 65536; do ./dynajs tests/args/bench_args.js parse $n; done
  for n in 16 256 4096 65536 1048576; do ./dynajs tests/args/bench_args.js pos $n; done
  for n in 16 256 4096 65536; do ./dynajs tests/args/bench_args.js help $n; done
  for n in 16 256 4096 65536; do ./dynajs tests/args/bench_args.js comp $n; done
  ./dynajs tests/args/bench_args.js growth 0 2000
  ./dynajs tests/args/bench_args.js growth 0 20000
  ./dynajs tests/args/bench_args.js growth 0 200000
  if command -v node >/dev/null 2>&1; then
    for n in 16 256 4096 16384; do node tests/args/bench_args_node.mjs parse $n; done
    for n in 16 256 4096 16384 65536; do node tests/args/bench_args_node.mjs pos $n; done
    node tests/args/bench_args_node.mjs growth 0 2000
    node tests/args/bench_args_node.mjs growth 0 20000
    node tests/args/bench_args_node.mjs growth 0 200000
  else echo "node: SKIP (not installed)"; fi
fi
echo "$(ts) END bench $what"
