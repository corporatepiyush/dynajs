#!/usr/bin/env dash
# tests/term/bench.sh [c|js|all] -- CPU and memory benchmarks of dyna:term (rule 11): the C cores (bench_term_core.c) against the
# memchr/memcpy floor and a naive byte-switch model, then the JS binding (bench_term.js) against TextDecoder and a JS scanner.
# Output: one text table per run on stdout; every line is timestamped at start and end. Run on the host (never in Docker, rule 9).
cd "$(dirname "$0")/../.." || exit 1
ts() { date '+%Y-%m-%d %H:%M:%S'; }
what=${1:-all}
echo "$(ts) START bench $what"
if [ "$what" = c ] || [ "$what" = all ]; then
  mkdir -p .obj
  clang -O2 -std=c17 -funsigned-char -Isrc/core -o .obj/bench_term_core tests/term/bench_term_core.c src/core/vtparse/vtparse.c src/core/ansi/*.c -lpthread -lm || exit 1
  for k in 0 1 2 3 4 5; do ./.obj/bench_term_core sweep $k; done
  ./.obj/bench_term_core ansi
  ./.obj/bench_term_core state
  for k in 0 1 5; do ./.obj/bench_term_core gb $k; done
  for k in 1 5; do ./.obj/bench_term_core growth $k; done
fi
if [ "$what" = grid ] || [ "$what" = all ]; then
  mkdir -p .obj
  clang -O2 -std=c17 -funsigned-char -Isrc/core -o .obj/bench_grid_core tests/term/bench_grid_core.c src/core/cellgrid/*.c src/core/layout/*.c src/core/ansi/*.c src/core/vtparse/vtparse.c src/core/unicode-width/*.c -lpthread -lm || exit 1
  for sz in "80 24" "200 60" "400 120"; do ./.obj/bench_grid_core frame $sz; done
  for n in 64 512 4096 16384 262144 1048576; do ./.obj/bench_grid_core sweep $n; done
  ./.obj/bench_grid_core growth
  for n in 64 512 4096 10000 262144 1048576; do ./.obj/bench_grid_core layout $n; done
fi
if [ "$what" = img ] || [ "$what" = all ]; then
  mkdir -p .obj
  clang -O2 -std=c17 -funsigned-char -Isrc/core -o .obj/bench_image_core tests/term/bench_image_core.c src/core/image-cells/*.c src/core/ansi/*.c src/core/vtparse/vtparse.c src/core/dyn-codec.c src/core/simdk/*.c -lpthread -lm || exit 1
  for n in 64 512 4096 16384 262144 1048576 4194304 16777216; do ./.obj/bench_image_core floor $n; done
  for op in sixel-median sixel-median-floyd sixel-fixed sixel-fixed-ordered cells-half cells-quad cells-braille kitty iterm2; do
    for n in 64 512 4096 16384 262144 1048576 4194304 16777216; do ./.obj/bench_image_core sweep $op $n; done
  done
  for op in sixel-median-floyd sixel-fixed-ordered cells-quad kitty iterm2; do ./.obj/bench_image_core growth $op; done
  ./dynajs tests/term/bench_image.js all
fi
if [ "$what" = js ] || [ "$what" = all ]; then
  ./dynajs tests/term/bench_term.js
fi
echo "$(ts) END bench $what"
