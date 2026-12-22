#!/usr/bin/env dash
# tests/term/bench_lineedit.sh -- CPU and memory of core/lineedit (rule 11): gap-buffer typing vs a naive flat array and the memmove floor,
# cursor motion, render, undo, history (up to 1M entries, dedupe) and repeated-run growth. Output: text table, timestamped at start and end.
# Run on the host (never in Docker, rule 9); one process per measurement so peak RSS is attributable.
cd "$(dirname "$0")/../.." || exit 1
ts() { date '+%Y-%m-%d %H:%M:%S'; }
echo "$(ts) START bench lineedit"
mkdir -p .obj
clang -O2 -std=c17 -funsigned-char -Isrc/core -o .obj/bench_lineedit_core tests/term/bench_lineedit_core.c src/core/lineedit/*.c src/core/unicode-width/*.c -lm || exit 1
B=.obj/bench_lineedit_core
for n in 64 512 4096 16384 262144 1048576; do
  for m in type-end type-mid naive-mid jump naive-jump; do $B $m $n 0; done
done
for n in 64 512 4096 16384 262144 1048576; do $B move $n 0; $B render $n 0; $B undo $n 0; done
for k in 1 2 3; do $B move 65536 $k; $B render 65536 $k; $B type-mid 65536 $k; done
$B render 1048576 1
$B jump 1048576 1
for n in 64 512 4096 16384 100000 262144; do $B hist $n 0; $B hist $n 1; $B hist $n 2; done
$B hist 1048576 0; $B hist 1048576 1
$B growth
echo "$(ts) END bench lineedit"
