#!/usr/bin/env dash
# Usage: dash tools/gcc-analyzer.sh [baseline|force] FILE.c...   env J = parallel jobs (default the CPU count); a missing FILE exits 2; exit 1 on a finding not in tools/gcc-analyzer-baseline.tsv or a stale row of those files
# (a header's rows count only when FILE... names every object); "baseline" rewrites the baseline (only the rows of FILE... unless it names every object); "force" ignores the pass key
# Copies the tree to .agent-work/gcc-an, builds it there with the newest GCC (tools/cc-gcc.sh), recompiles the objects of FILE... with -fanalyzer into .obj/analyzer
# and writes .obj/analyzer/build.log and findings.txt; prints the count per -Wanalyzer warning. Exit 1 when the copy or the build produced no rules.
cd "$(dirname "$0")/.." || exit 1
MODE=check
case "${1:-}" in baseline|force) MODE=$1; shift ;; esac
[ $# -ge 1 ] || { echo "usage: dash tools/gcc-analyzer.sh [baseline|force] FILE.c..." >&2; exit 2; }
FILES="$*"
GCC=$(sh tools/cc-gcc.sh) || exit 1
BASE=tools/gcc-analyzer-baseline.tsv; O=.obj/analyzer
keyof() { find src tools/gcc-analyzer.sh tools/cc-gcc.sh $BASE build.sh -type f \( -name "*.c" -o -name "*.h" -o -name "*.inc" -o -name "*.sh" -o -name "*.tsv" -o -name "*.mk" \) 2>/dev/null | LC_ALL=C sort | xargs cat | shasum | cut -c1-40; }
KEY=$(keyof)-$GCC-$(printf '%s' "$FILES" | shasum | cut -c1-12)
if [ $MODE = check ] && [ -f $O/pass.key ] && [ "$(cat $O/pass.key)" = "$KEY" ]; then echo "gcc-analyzer: sources, baseline and GCC unchanged since the last pass: skipped (sh tools/gcc-analyzer.sh force re-runs)"; exit 0; fi
G=.agent-work/gcc-an; O=.obj/analyzer
J=${J:-$( (sysctl -n hw.ncpu || nproc) 2>/dev/null)}
t0=$(date +%s)
mkdir -p $G
rsync -a --delete --exclude=.git --exclude=.claude --exclude=.obj --exclude=.obj-san --exclude=.obj-fuzz --exclude=.agent-work --exclude=.dev --exclude=dynajs --exclude='*.a' ./ $G/ || exit 1
( cd $G && CC=$GCC KEEP_GOING=1 ./build.sh release > gcc-build.log 2>&1; echo "gcc-analyzer: $GCC release build rc=$?, $(( $(date +%s) - t0 ))s, log $G/gcc-build.log"; grep -cE "error:|warning:" gcc-build.log | sed 's/^/gcc-analyzer: compiler diagnostics: /' )
R=$G/.obj/release
[ -f $R/rules.mk ] || { echo "gcc-analyzer: gcc build produced no rules"; exit 1; }
rm -rf $O; mkdir -p $O
sed -e "s#\\.obj/release#$O#g" -e 's#-MMD -MP -MF \$@\.d -c#-fanalyzer -DDYN_TRK_PLAIN -Wno-error -c#' $R/rules.mk > $O/rules.mk
tr ' ' '\n' < $R/objs.list | sed "s#\\.obj/release#$O#" | grep '\.o$' > $O/objs.all
: > $O/objs.list
for f in $FILES; do o="$O/${f%.c}.o"; if grep -qxF "$o" $O/objs.all; then echo "$o" >> $O/objs.list; else echo "gcc-analyzer: $f has no object of its own (an .inc.c is analyzed through the .c that includes it)" >&2; fi; done
[ -s $O/objs.list ] || { echo "gcc-analyzer: no object for the given files" >&2; exit 2; }
FULL=0; [ "$(sort -u $O/objs.list | wc -l)" = "$(wc -l < $O/objs.all)" ] && FULL=1
( cd $G && rm -rf $O && make -k -j"$J" -f ../../$O/rules.mk $(cat ../../$O/objs.list) > ../../$O/build.log 2>&1 )
if grep -qE 'internal compiler error|^make(\[[0-9]+\])?: \*\*\*' $O/build.log; then echo "gcc-analyzer: the compiler failed, so those files were NOT analyzed:"; grep -E 'internal compiler error|[*]{3}' $O/build.log | head -8; exit 1; fi
echo "gcc-analyzer: $GCC, $(wc -l < $O/objs.list) objects, $(( $(date +%s) - t0 ))s, log $O/build.log"
grep -oE '\[-Wanalyzer-[a-z0-9-]+\]' $O/build.log | sort | uniq -c | sort -rn
grep -E 'warning: .*\[-Wanalyzer-' $O/build.log | sed -E 's/^([^:]+):([0-9]+):[0-9]+: warning: (.*) (\[-Wanalyzer-[a-z0-9-]+\])$/\1:\2 \4 \3/' | sort -u > $O/findings.txt
echo "gcc-analyzer: $(wc -l < $O/findings.txt) distinct findings in $O/findings.txt"
gawk '{ split($1, a, ":"); print a[1] "\t" $2 }' $O/findings.txt | sort | uniq -c | gawk '{ print $2 "\t" $3 "\t" $1 }' > $O/keys.tsv
if [ $MODE = baseline ]; then
  if [ $FULL = 1 ]; then cp $O/keys.tsv $BASE; else [ -f $BASE ] || : > $BASE; { gawk -F'\t' -v set="$FILES" 'BEGIN { nset = split(set, A, " "); for (i = 1; i <= nset; i++) S[A[i]] = 1 } !($1 in S)' $BASE; cat $O/keys.tsv; } | sort > $O/base.new; cp $O/base.new $BASE; fi
  echo "gcc-analyzer: baseline written, $(wc -l < $BASE) rows"; exit 0
fi
[ -f $BASE ] || : > $BASE
gawk -F'\t' -v full=$FULL -v set="$FILES" 'BEGIN { nset = split(set, A, " "); for (i = 1; i <= nset; i++) S[A[i]] = 1 } FILENAME == ARGV[1] { if (!full && !($1 in S)) next; b[$1 FS $2] = $3; next } { if (!full && !($1 in S)) next; k = $1 FS $2; n[k] = $3; if ($3 > b[k] + 0) { print "new: " $1 " " $2 " (" $3 " now, " b[k] + 0 " allowed)"; bad++ } } END { for (k in b) if (n[k] + 0 < b[k]) { split(k, p, FS); print "stale baseline row (shrink it: sh tools/gcc-analyzer.sh baseline FILE.c...): " p[1] " " p[2] " (" n[k] + 0 " now, " b[k] " listed)"; bad++ } exit bad > 0 }' $BASE $O/keys.tsv
rc=$?
[ $rc = 0 ] && { echo "gcc-analyzer: no new finding against $BASE"; echo "$KEY" > $O/pass.key; } || echo "gcc-analyzer: findings differ from $BASE"
exit $rc
