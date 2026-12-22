#!/usr/bin/env dash
# Usage: dash tools/analyze.sh [gcc|clang|both] FILE.c...   (default both; FILE is a path under src/)
# Runs GCC -fanalyzer and/or the clang static analyzer on single files and prints every finding with its full path of events,
# so a stuck agent can see which branch, free, NULL or uninitialized value the tools think is reached. Run it when a test fails
# or a crash, leak or odd value has no explanation, and on every file you change. 1 to 20 s per file and tool.
# Needs: ./build.sh run once (writes .obj/release/rules.mk, clang) and sh tools/gcc-analyzer.sh once (writes .obj/analyzer/rules.mk, GCC).
# Exit 0 when nothing was reported, 1 when a tool reported something, 2 on a usage error or a missing rules file. Output in .agent-work/analyze/.
cd "$(dirname "$0")/.." || exit 2
mode=both
case "${1:-}" in gcc|clang|both) mode=$1; shift ;; esac
[ $# -gt 0 ] || { sed -n 2p "$0" | cut -c3-; exit 2; }
O=.agent-work/analyze; mkdir -p $O
rc=0
rule_cmd() { # rules.mk FILE -> the compile command of FILE's object
  gawk -v f="$2" 'index($0, ": " f) && /^\.obj[^:]*\.o:/ { getline; getline; getline; sub(/^[\t ]*@/, ""); print; exit }' "$1"
}
for f in "$@"; do
  n=$(printf '%s' "$f" | tr / _)
  if [ "$mode" = gcc ] || [ "$mode" = both ]; then
    R=.obj/analyzer/rules.mk
    [ -f $R ] || { echo "analyze: $R is missing: run sh tools/gcc-analyzer.sh once" >&2; exit 2; }
    cmd=$(rule_cmd $R "$f")
    if [ -z "$cmd" ]; then echo "[gcc $f] no compile rule (is it a src/**/*.c file the build compiles?)"; else
      cmd=$(printf '%s' "$cmd" | gawk -v o="$O/$n.gcc.o" -v f="$f" '{ gsub(/\$@/, o); gsub(/\$</, f); gsub(/-MMD -MP -MF [^ ]+/, ""); print }')
      t=$(date +%s)
      eval "$cmd" > $O/$n.gcc.log 2>&1
      if grep -q 'warning:.*analyzer\|error:' $O/$n.gcc.log; then rc=1; head -150 $O/$n.gcc.log; else echo "[gcc $f] clean ($(( $(date +%s) - t ))s)"; fi
    fi
  fi
  if [ "$mode" = clang ] || [ "$mode" = both ]; then
    R=.obj/release/rules.mk
    [ -f $R ] || { echo "analyze: $R is missing: run ./build.sh release once" >&2; exit 2; }
    cmd=$(rule_cmd $R "$f")
    if [ -z "$cmd" ]; then echo "[clang $f] no compile rule"; else
      cmd=$(printf '%s' "$cmd" | gawk -v f="$f" '{ gsub(/ -Werror/, ""); gsub(/ -ftrivial-auto-var-init=zero/, ""); gsub(/-MMD -MP -MF [^ ]+/, ""); sub(/ -c /, " --analyze -Xclang -analyzer-output=text "); gsub(/\$@/, "/dev/null"); gsub(/\$</, f); print }')
      t=$(date +%s)
      eval "$cmd" > $O/$n.clang.log 2>&1
      if grep -q 'warning:\|error:' $O/$n.clang.log; then rc=1; head -150 $O/$n.clang.log; else echo "[clang $f] clean ($(( $(date +%s) - t ))s)"; fi
    fi
  fi
done
exit $rc
