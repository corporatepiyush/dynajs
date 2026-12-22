#!/usr/bin/env dash
# tests/term/bench_prompt.sh -- CPU and memory of core/prompt (rule 11): list build, incremental refilter per keystroke, the fuzzy scorer against a boolean
# subsequence floor, cursor moves with a 20-row render, repeated-run growth (RSS plateau), then the same through the engine (prompt.List, prompt.fuzzy).
# Output: text table, timestamped at start and end. Run on the host (never in Docker, rule 9); one process per measurement so peak RSS is attributable.
cd "$(dirname "$0")/../.." || exit 1
ts() { date '+%Y-%m-%d %H:%M:%S'; }
echo "$(ts) START bench prompt"
mkdir -p .obj
clang -O2 -std=c17 -Isrc/core -o .obj/bench_prompt_core tests/term/bench_prompt_core.c src/core/prompt/*.c src/core/unicode-width/*.c -lm || exit 1
B=.obj/bench_prompt_core
for n in 64 512 4096 16384 262144 1048576; do
  for m in build type erase fuzzy floor cmd; do $B $m $n; done
done
for n in 4096 262144; do $B growth $n 40; done
for n in 64 512 4096 16384 262144 1048576; do ./dynajs tests/term/bench_prompt.js $n; done
for n in 4096 262144; do ./dynajs tests/term/bench_prompt.js $n 40 labels; ./dynajs tests/term/bench_prompt.js $n 40; done
echo "$(ts) END bench prompt"
