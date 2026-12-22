#!/usr/bin/env dash
# Usage: dash tools/clang-ctu.sh [baseline|force] FILE.c...   clang static analyzer in cross-translation-unit mode over FILE... (the whole src tree takes about 7 min); a missing FILE exits 2
# Builds a compile database from .obj/release/rules.mk (run ./build.sh release once), runs analyze-build --ctu (Homebrew llvm), extracts every
# diagnostic from the plists into .agent-work/ctu/findings.tsv (file:line, checker, text) and compares per (file, checker) counts with
# tools/clang-ctu-baseline.tsv: exit 1 on a finding that is not in it or a baseline row that no longer matches (shrink-only); "baseline" rewrites it.
# A pass key (sources, baseline, script, clang version) skips the run when nothing changed. Per-file view with event paths: tools/analyze.sh clang FILE.
cd "$(dirname "$0")/.." || exit 1
MODE=check
case "${1:-}" in baseline|force) MODE=$1; shift ;; esac
[ $# -ge 1 ] || { echo "usage: dash tools/clang-ctu.sh [baseline|force] FILE.c..." >&2; exit 2; }
FILES="$*"
BASE=tools/clang-ctu-baseline.tsv; O=.agent-work/ctu; R=.obj/release/rules.mk
export PATH=/opt/homebrew/opt/llvm/bin:$PATH
command -v analyze-build >/dev/null 2>&1 || { echo "clang-ctu: analyze-build not found (brew install llvm)"; exit 2; }
[ -f $R ] || { echo "clang-ctu: $R is missing: run ./build.sh release once"; exit 2; }
CV=$(clang --version 2>/dev/null | sed -n 1p)
keyof() { find src tools/clang-ctu.sh $BASE -type f \( -name "*.c" -o -name "*.h" -o -name "*.inc" -o -name "*.sh" -o -name "*.tsv" \) 2>/dev/null | LC_ALL=C sort | xargs cat | shasum | cut -c1-40; }
KEY="$(keyof)-$CV-$(printf '%s' "$FILES" | shasum | cut -c1-12)"
if [ $MODE = check ] && [ -f $O/pass.key ] && [ "$(cat $O/pass.key)" = "$KEY" ]; then echo "clang-ctu: sources, baseline and clang unchanged since the last pass: skipped"; exit 0; fi
t0=$(date +%s)
rm -rf $O; mkdir -p $O
D=$(pwd)
gawk -v D="$D" -v set="$FILES" 'BEGIN { nset = split(set, A, " "); for (i = 1; i <= nset; i++) S[A[i]] = 1 } index($0, ".obj/release/") == 1 && /\.o: src\// { f = $2; getline; getline; getline; if (!(f in S)) next; c = $0; sub(/^[\t ]*@/, "", c)
  gsub(/ -Werror/, "", c); gsub(/ -ftrivial-auto-var-init=zero/, "", c); gsub(/ -fzero-call-used-regs=used-gpr/, "", c); gsub(/-MMD -MP -MF [^ ]+/, "", c)
  gsub(/\$@/, "/dev/null", c); gsub(/\$</, f, c)
  if (f ~ /^src\/fuzz\//) next
  gsub(/\\/, "\\\\", c); gsub(/"/, "\\\"", c)
  n++; E[n] = "{\"directory\":\"" D "\",\"command\":\"" c "\",\"file\":\"" f "\"}" }
  END { print "["; for (i = 1; i <= n; i++) print E[i] (i < n ? "," : ""); print "]" }' $R > $O/cc.json
NF=$(grep -c '"file"' $O/cc.json)
[ "$NF" -gt 0 ] || { echo "clang-ctu: no compile rule for the given files" >&2; exit 2; }
NALL=$(gawk 'index($0, ".obj/release/") == 1 && /\.o: src\// && $2 !~ /^src\/fuzz\//' $R | wc -l | tr -d ' ')
FULL=0; [ "$NF" = "$NALL" ] && FULL=1
echo "clang-ctu: $NF files, $CV"
analyze-build --cdb $O/cc.json --ctu --ctu-dir $O/ctu --output $O/out --plist --disable-checker deadcode.DeadStores > $O/run.log 2>&1 || { echo "clang-ctu: analyze-build failed, see $O/run.log"; tail -5 $O/run.log; exit 2; }
for f in $O/out/*/*.plist; do
  [ -f "$f" ] || continue
  gawk -v ROOT="$D/" '
  /<key>files<\/key>/ { inf = 1; next }
  inf && /<string>/ { s = $0; gsub(/.*<string>|<\/string>.*/, "", s); F[nf++] = s; next }
  inf && /<\/array>/ { inf = 0; next }
  /^   <key>description<\/key>/ { d = $0; gsub(/.*<key>description<\/key><string>|<\/string>.*/, "", d); next }
  /^   <key>check_name<\/key>/ { c = $0; gsub(/.*<key>check_name<\/key><string>|<\/string>.*/, "", c); want = 1; next }
  want && /^  <key>location<\/key>/ { getline; getline; l = $0; gsub(/[^0-9]/, "", l); getline; getline; fi = $0; gsub(/[^0-9]/, "", fi); n++; L[n] = l; FI[n] = fi + 0; C[n] = c; D[n] = d; want = 0 }
  END { for (i = 1; i <= n; i++) { p = F[FI[i]]; sub(ROOT, "", p); print p ":" L[i] "\t" C[i] "\t" D[i] } }' "$f"
done | LC_ALL=C sort > $O/findings.tsv
echo "clang-ctu: $(wc -l < $O/findings.tsv | tr -d ' ') findings in $(( $(date +%s) - t0 ))s ($O/findings.tsv)"
gawk -F'\t' '{ split($1, a, ":"); print a[1] "\t" $2 }' $O/findings.tsv | sort | uniq -c | gawk '{ print $2 "\t" $3 "\t" $1 }' > $O/keys.tsv
if [ $MODE = baseline ]; then
  if [ $FULL = 1 ]; then cp $O/keys.tsv $BASE; else [ -f $BASE ] || : > $BASE; { gawk -F'\t' -v set="$FILES" 'BEGIN { nset = split(set, A, " "); for (i = 1; i <= nset; i++) S[A[i]] = 1 } !($1 in S)' $BASE; cat $O/keys.tsv; } | sort > $O/base.new; cp $O/base.new $BASE; fi
  echo "$KEY" > $O/pass.key; echo "clang-ctu: baseline written, $(wc -l < $BASE | tr -d ' ') rows"; exit 0
fi
[ -f $BASE ] || : > $BASE
gawk -F'\t' -v full=$FULL -v set="$FILES" 'BEGIN { nset = split(set, A, " "); for (i = 1; i <= nset; i++) S[A[i]] = 1 } FILENAME == ARGV[1] { if (!full && !($1 in S)) next; b[$1 FS $2] = $3; next } { if (!full && !($1 in S)) next; k = $1 FS $2; n[k] = $3; if ($3 > b[k] + 0) { print "new: " $1 " " $2 " (" $3 " now, " b[k] + 0 " allowed)"; bad++ } } END { for (k in b) if (n[k] + 0 < b[k]) { split(k, p, FS); print "stale baseline row (shrink it: dash tools/clang-ctu.sh baseline FILE.c...): " p[1] " " p[2] " (" n[k] + 0 " now, " b[k] " listed)"; bad++ } exit bad > 0 }' $BASE $O/keys.tsv
rc=$?
[ $rc = 0 ] && { echo "clang-ctu: no new finding against $BASE"; echo "$KEY" > $O/pass.key; } || echo "clang-ctu: findings differ from $BASE"
exit $rc
