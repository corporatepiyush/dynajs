#!/usr/bin/env dash
# Usage: dash tests/ctest/ctest-key.sh cc|closure|record|keys   (driven by tests/ctest/run.sh; any other subcommand prints usage and exits 2)
# tests/ctest/ctest-key.sh -- the per-target ctest key (v2). run.sh drives it; compute keys only with `run.sh --key`.
#   cc NAME ARGS...  compiler shim: runs the real NAME, then appends what that call read to $CTK_RAW
#   closure          $CTK_WORK/funcs + globals -> $CTK_WORK/c/TARGET: the recipe arm plus every helper and global it names
#   record TARGET    $CTK_RAW + literal paths of the test sources -> $CTK_DEPS/TARGET.rec (or TARGET.why: not recordable)
#   keys             stdin "TARGET<TAB>v1key" -> stdout "TARGET<TAB>v2key"
# A record lists: F file, N path that must stay absent, T tree, D data files of a tree, G glob, L dir listing,
# O engine object (deps from its .o.d, command from rules.mk), X file outside the tree, E env name, J engine/JS driven.
# TARGET.names (functions a coverage build of the passed recipe executed) + TARGET.fkey give a function-level key (k4-):
# C inputs count by residue and by the text of the executed functions (tools/js/fnkey.js); a source none of whose
# functions the build executed counts whole. Measured shared objects get their own -cov cache. k4 is used only while it
# equals the TARGET.fkey stored at measurement (CTK_FKEY=TARGET stores it); otherwise the file-level key.
# CTK_COV=1: the shim adds clang source coverage to every compiler call. CTK_OUTPUTS=FILE: every -o path, absolute.
# Key = v1 key when there is no usable record; v1+JS hash for engine/JS driven targets; "gone-..." (never cached) when a
# recorded file disappeared; else a hash of the closure, toolchain, env and every recorded input.
set -u
export LC_ALL=C
AWK=${CTK_AWK:-$(command -v gawk || command -v awk)}
TAB=$(printf '\t')
CTK_VERSION=2-$(shasum < "$0" | cut -c1-12)

norm_awk='
function norm(p,   n, a, i, out, m, s) {
  if (substr(p, 1, 1) != "/") p = cwd "/" p
  n = split(p, a, "/"); m = 0
  for (i = 1; i <= n; i++) {
    if (a[i] == "" || a[i] == ".") continue
    if (a[i] == "..") { if (m) m--; continue }
    s[++m] = a[i]
  }
  out = ""; for (i = 1; i <= m; i++) out = out "/" s[i]
  return out == "" ? "/" : out
}
function rel(p) {
  if (p == root) return "."
  if (index(p, root "/") == 1) return substr(p, length(root) + 2)
  return ""
}
function deps_of(line,   n, a, i) {
  gsub(/\\ /, "\001", line); n = split(line, a, /[ \t]+/); ndep = 0
  for (i = 1; i <= n; i++) {
    if (a[i] == "" || a[i] == "\\" || a[i] ~ /:$/) continue
    gsub(/\001/, " ", a[i]); dep[++ndep] = a[i]
  }
}'

classify_deps() {
  "$AWK" -v root="$CTK_ROOT" -v cwd="$PWD" "$norm_awk"'
  { deps_of($0)
    for (i = 1; i <= ndep; i++) {
      p = norm(dep[i]); r = rel(p)
      if (index(p, "\t")) { print "Q\ttab in a path"; continue }
      if (r == "") {
        if (p ~ /\/SDKSettings\.json$/) print "X\t" p
        else if (p !~ /^\/(Library|Applications|usr\/include|usr\/lib|System)\// && p !~ /\/lib\/clang\/[0-9]+\/include\//) print "X\t" p
      } else if (r == ".obj/repl_src.inc") print "F\trepl.js"
      else if (r ~ /^\.obj[^\/]*\/[^\/]*-unity\.c$/) continue
      else if (r ~ /^\.obj/) print "Q\tgenerated input " r
      else print "F\t" r
    } }'
}

relpath() {
  "$AWK" -v root="$CTK_ROOT" -v cwd="$PWD" -v p="$1" "$norm_awk"'BEGIN { q = norm(p); r = rel(q); print r == "" ? q : r }'
}

obj_input() {
  r=$(relpath "$1")
  case $r in
    .obj/release/*|.obj-san/*|.obj-tsan/*)
      if [ -f "$CTK_ROOT/${r%.o}.o.d" ]; then printf 'O\t%s\n' "$r"; return; fi ;;
  esac
  if [ -f "$1.ctk" ]; then
    have=$(shasum < "$1" | cut -c1-40)
    if [ "$(sed -n 's/^S	//p' "$1.ctk")" = "$have" ]; then grep -v '^S' "$1.ctk"; return; fi
    printf 'Q\tstale object record %s\n' "$r"; return
  fi
  printf 'Q\tobject without a record %s\n' "$r"
}

observe() {
  real=$1 rc=$2; shift 2
  w=$(mktemp -d "$CTK_WORK/cc.XXXXXX") || { printf 'Q\tmktemp\n' >> "$CTK_RAW"; return 1; }
  : > "$w/src"; : > "$w/obj"; : > "$w/out"
  compile_only=0 output="" want="" n=$#
  while [ "$n" -gt 0 ]; do
    a=$1; shift; n=$((n - 1))
    if [ -n "$want" ]; then
      case $want in
        o) output=$a ;;
        I) printf 'I\t%s\n' "$(relpath "$a")" >> "$w/out"; set -- "$@" "$a" ;;
        L) case $(relpath "$a") in /*) : ;; *) printf 'Q\tlibrary dir inside the tree %s\n' "$a" >> "$w/out" ;; esac ;;
        drop) : ;;
        link) if [ -f "$a" ]; then printf 'F\t%s\n' "$(relpath "$a")" >> "$w/out"; fi ;;
        *) set -- "$@" "$a" ;;
      esac
      want=""; continue
    fi
    case $a in
      -o) want=o ;;
      -o?*) output=${a#-o} ;;
      -c) compile_only=1 ;;
      -MD|-MMD|-MP|-M|-MM) : ;;
      -Xlinker) want=link ;;
      -MF|-MT|-MQ|-l|-framework|-u|-z|-T|-e) want=drop ;;
      -L) want=L ;;
      -I|-isystem|-iquote|-idirafter) set -- "$@" "$a"; want=I ;;
      -include|-D|-U|-x|-arch|-isysroot|-target|--param|-Xclang|-mllvm) set -- "$@" "$a"; want=keep ;;
      -include-pch|@*) printf 'Q\tunsupported argument %s\n' "$a" >> "$w/out" ;;
      -I?*) printf 'I\t%s\n' "$(relpath "${a#-I}")" >> "$w/out"; set -- "$@" "$a" ;;
      -L?*) case $(relpath "${a#-L}") in /*) : ;; *) printf 'Q\tlibrary dir inside the tree %s\n' "$a" >> "$w/out" ;; esac ;;
      -l?*) : ;;
      -Wl,*) printf '%s\n' "${a#-Wl,}" | tr ',=' '\n\n' > "$w/wl"
        while IFS= read -r v; do if [ -f "$v" ]; then printf 'F\t%s\n' "$(relpath "$v")" >> "$w/out"; fi; done < "$w/wl" ;;
      -f*=*) v=${a#*=}; if [ -f "$v" ]; then printf 'F\t%s\n' "$(relpath "$v")" >> "$w/out"; fi; set -- "$@" "$a" ;;
      -) : ;;
      -*) set -- "$@" "$a" ;;
      *.c|*.m|*.cc|*.cpp|*.s|*.S) printf '%s\n' "$a" >> "$w/src" ;;
      *.o) printf '%s\n' "$a" >> "$w/obj" ;;
      *.a|*.so|*.dylib|*.tbd)
        r=$(relpath "$a")
        case $r in
          libdynajs.a)
            if [ -f "$CTK_ROOT/.obj/release/objs.list" ]; then
              for o in $(cat "$CTK_ROOT/.obj/release/objs.list"); do
                if [ "$CTK_ROOT/$o" -nt "$a" ]; then printf 'Q\tlibdynajs.a is older than %s\n' "$o" >> "$w/out"; fi
                printf 'O\t%s\n' "$o" >> "$w/out"
              done
            else printf 'Q\tno objs.list for libdynajs.a\n' >> "$w/out"; fi ;;
          /*) printf 'X\t%s\n' "$r" >> "$w/out" ;;
          *) printf 'Q\tlibrary inside the tree %s\n' "$r" >> "$w/out" ;;
        esac ;;
      *) if [ -f "$a" ]; then printf 'F\t%s\n' "$(relpath "$a")" >> "$w/out"; else set -- "$@" "$a"; fi ;;
    esac
  done
  if [ "$rc" -ne 0 ]; then
    while IFS= read -r s; do
      if [ -e "$s" ]; then printf 'F\t%s\n' "$(relpath "$s")"; else printf 'N\t%s\n' "$(relpath "$s")"; fi
    done < "$w/src" >> "$w/out"
    cp "$w/out" "$CTK_RAW.cc.${w##*/}" || return 1
  else
    while IFS= read -r s; do
      if "$real" "$@" -w -M "$s" > "$w/m" 2> /dev/null; then
        "$AWK" '{ if (sub(/\\$/, "")) { b = b $0 " "; next } print b $0; b = "" }' "$w/m" | classify_deps >> "$w/out"
      else printf 'Q\tno dependency list for %s\n' "$s" >> "$w/out"; fi
    done < "$w/src"
    if [ "$compile_only" = 0 ]; then
      while IFS= read -r o; do obj_input "$o" >> "$w/out"; done < "$w/obj"
    fi
    if [ -s "$w/src" ] || [ -s "$w/obj" ]; then printf 'K\tcc\n' >> "$w/out"; fi
    cp "$w/out" "$CTK_RAW.cc.${w##*/}" || return 1
    if [ "$compile_only" = 1 ] && [ -n "$output" ] && [ -f "$output" ]; then
      { grep -v '^K' "$w/out"; printf 'S\t%s\n' "$(shasum < "$output" | cut -c1-40)"; } > "$w/side"
      mv "$w/side" "$output.ctk"
    fi
  fi
  rm -rf "$w"
  return 0
}

cmd_cc() {
  name=$1; shift
  real=$(PATH=$CTK_ORIG_PATH command -v "$name") || { echo "ctest-key: no $name" >&2; exit 127; }
  if [ -n "${CTK_COV:-}" ]; then
    if [ "$(uname -s)" = Linux ]; then
      "$real" "$@" -fprofile-instr-generate -fcoverage-mapping -mllvm -runtime-counter-relocation -Wno-unused-command-line-argument
    else
      "$real" "$@" -fprofile-instr-generate -fcoverage-mapping -Wno-unused-command-line-argument
    fi
  else "$real" "$@"; fi
  rc=$?
  if [ -n "${CTK_OUTPUTS:-}" ]; then
    prev=""
    for a; do
      if [ "$prev" = -o ]; then case $a in /*) printf '%s\n' "$a" ;; *) printf '%s/%s\n' "$PWD" "$a" ;; esac >> "$CTK_OUTPUTS"; fi
      prev=$a
    done
  fi
  if [ -n "${CTK_RAW:-}" ]; then
    : > "$CTK_RAW.pending.$$"
    (observe "$real" "$rc" "$@") < /dev/null > /dev/null 2>&1 && rm -f "$CTK_RAW.pending.$$"
  fi
  exit "$rc"
}

cmd_closure() {
  mkdir -p "$CTK_WORK/c" "$CTK_WORK/r"
  "$AWK" -v dir="$CTK_WORK" -v targets="$*" -v engctx="$ENG_CTX_TARGETS" '
  FNR == 1 { file++ }
  file == 1 {
    if (/^        [^ ].*\)$/) {
      s = $0; sub(/^ +/, "", s); sub(/\)$/, "", s); nl = split(s, lab, / \| /); inarm = 1; body = $0 "\n"
      next
    }
    if (inarm) { body = body $0 "\n"; if (/^        ;;$/) { for (i = 1; i <= nl; i++) arm[lab[i]] = body; inarm = 0 } }
    next
  }
  file == 2 {
    if (/^[A-Za-z_][A-Za-z0-9_-]* \(\) $/) { cur = $1; fn[cur] = "" }
    if (cur != "") fn[cur] = fn[cur] $0 "\n"
    next
  }
  file == 3 { e = index($0, "="); gl[substr($0, 1, e - 1)] = $0 "\n" }
  function walk(text,   n, tok, i, w, p, rest) {
    rest = text
    while (match(rest, /_c_regression_targets [A-Za-z0-9_-]+/)) {
      w = substr(rest, RSTART + 22, RLENGTH - 22); rest = substr(rest, RSTART + RLENGTH)
      if (w in arm && !(("a:" w) in seen)) { seen["a:" w] = 1; out = out arm[w]; walk(arm[w]) }
    }
    n = split(text, tok, /[^A-Za-z0-9_-]+/)
    for (i = 1; i <= n; i++) {
      w = tok[i]
      if (w in fn && !(w in skip) && !(("f:" w) in seen)) { seen["f:" w] = 1; out = out fn[w]; walk(fn[w]) }
      if (w in gl && !(("g:" w) in seen)) { seen["g:" w] = 1; out = out gl[w]; walk(gl[w]) }
    }
  }
  END {
    skip["_c_regression_targets"] = 1; skip["ctest_key"] = 1; skip["one"] = 1; skip["dlog"] = 1
    for (w in fn) if (w ~ /^ctk_/) skip[w] = 1
    ne = split(engctx, ec, /[ \n]+/); for (i = 1; i <= ne; i++) eng[ec[i]] = 1
    nt = split(targets, t, " ")
    for (k = 1; k <= nt; k++) {
      if (!(t[k] in arm)) continue
      split("", seen); out = ""
      seen["a:" t[k]] = 1; out = arm[t[k]]; walk(arm[t[k]])
      if (t[k] in eng) { seen["f:eng_ctx"] = 1; out = out fn["eng_ctx"]; walk(fn["eng_ctx"]) }
      f = dir "/r/" t[k]; printf "%s", out > f; close(f)
      f = dir "/c/" t[k]; printf "%s%s", out, fn["one"] > f; close(f)
    }
  }' "$CTK_WORK/recipes" "$CTK_WORK/funcs" "$CTK_WORK/globals"
}

js_driven() {
  grep -qE '\$\{?DYNAJS|_require_native_bin|_require_dynajs|\.m?js([^A-Za-z0-9_]|$)|(\./|\.obj[a-z-]*/)dynajs([^A-Za-z0-9_.-]|$)' "$1"
}

literals() {
  "$AWK" -v code="$1" '
  FNR == 1 { inc = 0 }
  {
    n = length($0)
    if (code == "sh") { if ($0 !~ /^[ \t]*#/) print FILENAME "\t" $0; next }
    i = 1
    while (i <= n) {
      if (inc) { j = index(substr($0, i), "*/"); if (!j) break; i += j + 1; inc = 0; continue }
      c = substr($0, i, 1)
      if (c == "/" && substr($0, i + 1, 1) == "*") { inc = 1; i += 2; continue }
      if (c == "/" && substr($0, i + 1, 1) == "/") break
      if (c == "\"" || c == "`" || c == "\047") {
        s = ""; i++
        while (i <= n) {
          d = substr($0, i, 1)
          if (d == "\\") { s = s " "; i += 2; continue }
          if (d == c) break
          s = s d; i++
        }
        i++
        if (s != "") print FILENAME "\t" s
        continue
      }
      i++
    }
  }' "$2"
}

scan_file() {
  f=$1 kind=c
  case $f in *.sh) kind=sh ;; esac
  d=$(dirname "$f")
  literals "$kind" "$f" | cut -f2- > "$w/lit"
  grep ' ' "$w/lit" | while IFS= read -r p; do case $p in tests/*|src/*|third_party/*) [ ! -f "$p" ] || printf 'F\t%s\n' "$p" ;; esac; done
  < "$w/lit" tr -s ' \t"'\''`(),;=:{}[]|&' '\n' | sort -u |
  while IFS= read -r p; do
    p=${p%.}
    case $p in
      ''|/*|.obj*|-*|*'<'*|*'>'*|*'$'*|*'\'*|*'?'*|*'#'*|*'@'*|*'!'*|*'+'*|*'^'*|*'~'*) continue ;;
      .|..|./|../|*//*) continue ;;
      ./dynajs|*obj-san/dynajs) printf 'J\tspawns the engine: %s in %s\n' "$p" "$f"; continue ;;
    esac
    case $p in
      */*) : ;;
      *.js|*.mjs|*.json|*.txt|*.bin|*.pem|*.crt|*.csv|*.tsv|*.rsp|*.xml|*.yaml|*.toml|*.html|*.conf|*.sh|*.dict|*.safetensors|*.model|*.vocab) : ;;
      *) continue ;;
    esac
    p=${p#./}
    case $p in
      *'%'*|*'*'*)
        case $p in tests/*|src/*|third_party/*|tools/*) : ;; *) continue ;; esac
        pre=${p%%[%*]*}
        pre=${pre%/*}
        case $pre in
          tests|src|third_party|tools) printf 'Q\tpattern over a whole top directory: %s in %s\n' "$p" "$f" ;;
          *) printf 'T\t%s\n' "$pre" ;;
        esac
        continue ;;
    esac
    case $p in
      tests/*|src/*|third_party/*|tools/*) q=$p ;;
      *) if [ -e "$d/$p" ]; then q=$(relpath "$d/$p"); elif [ -e "$p" ]; then q=$p; else continue; fi ;;
    esac
    case $q in /*|.obj*) continue ;; esac
    case $p in tests/|src/) printf 'Q\ta path is built on a whole top directory: %s in %s\n' "$p" "$f"; continue ;; esac
    q=${q%/}
    if [ -f "$q" ]; then printf 'F\t%s\n' "$q"
    elif [ -d "$q" ]; then
      case $q in
        .|tests|src|third_party|tools) : ;;
        *) if [ "$kind" = c ]; then printf 'T\t%s\n' "$q"; fi ;;
      esac
    elif [ ! -e "$q" ]; then
      case $q in tests/*|src/*|third_party/*|tools/*) printf 'N\t%s\n' "$q" ;; esac
    fi
  done
}

cmd_record() {
  t=$1
  rec=$CTK_DEPS/$t.rec why=$CTK_DEPS/$t.why r=$CTK_WORK/r/$t
  mkdir -p "$CTK_DEPS"
  rm -f "$why"
  refuse() { printf '%s\n' "$1" > "$why"; rm -f "$rec"; exit 1; }
  rm -f "$rec"
  [ -s "$r" ] || refuse "no recipe closure"
  if grep -q 'docker run' "$r"; then refuse "runs inside docker"; fi
  ch=$(shasum < "$CTK_WORK/c/$t" | cut -c1-16)
  w=$(mktemp -d "$CTK_WORK/rec.XXXXXX") || refuse mktemp
  for f in "$CTK_RAW".pending.*; do [ ! -e "$f" ] || refuse "a compiler call was not recorded to its end"; done
  : > "$w/raw"
  for f in "$CTK_RAW".cc.*; do [ ! -e "$f" ] || cat "$f" >> "$w/raw" || refuse "cannot read $f"; done
  sort -u -o "$w/raw" "$w/raw" || refuse sort
  if grep -q '^Q' "$w/raw"; then refuse "$(grep '^Q' "$w/raw" | head -5 | cut -f2-)"; fi
  if grep -q 'ENG_CC' "$r" && grep -q '^CC=.*/' "$ENG_OBJ/flags.env" 2> /dev/null; then refuse "absolute CC bypasses the compiler shim"; fi
  if js_driven "$r"; then
    printf 'J\trecipe runs the engine or a script\n' >> "$w/raw"
  else
    grep -q '^K' "$w/raw" || refuse "no compiler call was seen"
  fi
  cp "$w/raw" "$w/all"
  if ! grep -q '^J' "$w/all"; then
    : > "$w/done"
    sed -n 's/^F	//p' "$w/raw" | grep -E '^(tests|src/fuzz)/.*\.(c|h|inc|sh|js|mjs)$' > "$w/queue"
    sed -n 's/^F	//p' "$w/raw" | grep -E '\.sh$' >> "$w/queue"
    tr -s ' \t"'\'';|&()<>{}=' '\n' < "$r" | sed 's|^\./||' | grep -E '^(tests|tools|src|third_party)/' | sort -u > "$w/words"
    while IFS= read -r p; do
      case $p in
        *'$'*|*'%'*|*/) : ;;
        *'*'*) printf 'G\t%s\n' "$p" ;;
        *) if [ -f "$p" ]; then
             printf 'F\t%s\n' "$p"
             case $p in *.sh) printf '%s\n' "$p" >> "$w/queue" ;; esac
           elif [ -d "$p" ]; then
             case $p in tests/*|src/fuzz/*) printf 'T\t%s\n' "$p" ;; esac
           elif [ ! -e "$p" ]; then
             printf 'N\t%s\n' "$p"
           fi ;;
      esac
    done < "$w/words" >> "$w/all"
    if grep -q 'fetch-ui-deps' "$r"; then printf 'T\tthird_party/ui\nF\ttools/fetch-ui-deps.sh\n' >> "$w/all"; fi
    round=0
    while [ -s "$w/queue" ] && [ "$round" -lt 8 ]; do
      sort -u "$w/queue" | grep -Fxv -f "$w/done" > "$w/now"
      : > "$w/queue"
      while IFS= read -r f; do
        [ -f "$f" ] || continue
        scan_file "$f" > "$w/found"
        cat "$w/found" >> "$w/all"
        sed -n 's/^F	//p' "$w/found" | grep -E '\.(js|mjs|sh)$' >> "$w/queue"
        grep -ohE 'getenv\("[A-Z][A-Z0-9_]*"\)|env\.[A-Z][A-Z0-9_]+' "$f" | sed -E 's/getenv\("//; s/"\)//; s/env\.//; s/^/E	/' >> "$w/all"
        if grep '__FILE__' "$f" | grep -qE 'f?open *\(|opendir|dirname|strrchr|realpath'; then printf 'T\t%s\n' "$(dirname "$f")" >> "$w/all"; fi
        if grep -qE '"openssl[ "]|OPENSSL\"\)' "$f"; then
          for v in "$(command -v openssl)" /opt/homebrew/bin/openssl; do [ ! -f "$v" ] || printf 'X\t%s\n' "$v" >> "$w/all"; done
        fi
      done < "$w/now"
      cat "$w/now" >> "$w/done"
      round=$((round + 1))
    done
    if grep -q '^Q' "$w/all"; then refuse "$(grep '^Q' "$w/all" | head -5 | cut -f2-)"; fi
  fi
  if grep -q '^J' "$w/all"; then
    grep '^J' "$w/all" | head -1 > "$w/body"
  else
    grep -oE '\$\{?[A-Z][A-Z0-9_]{2,}' "$r" | sed -E 's/\$\{?/E	/' >> "$w/all"
    sed -n 's/^F	//p' "$w/all" | grep -E '^tests/[^/]+/.*\.c$' | cut -d/ -f1,2 | sort -u | sed 's/^/D	/' >> "$w/all"
    printf 'F\ttests/asan_suppressions.txt\n' >> "$w/all"
    if grep -q '_ctest_src' "$r"; then sed -n 's/^F	//p' "$w/all" | sed -n 's|^tests/[^/]*/\([^/]*\.c\)$|G	tests/*/\1|p' >> "$w/all"; fi
    { sed -n 's/^F	//p' "$w/all" | grep -E '\.(c|h|inc)$' | awk '{ if (!sub(/\/[^\/]*$/, "")) $0 = "."; print }'
      sed -n 's/^I	//p' "$w/all" | grep -vE '^(/|\.obj)'; } | sort -u | sed 's/^/L	/' >> "$w/all"
    grep -E '^(F|N|T|D|G|L|O|X|E)	' "$w/all" | sort -u > "$w/body"
    sed -n 's/^O	//p' "$w/body" > "$w/objs"
    while IFS= read -r o; do
      stale=$("$AWK" '{ if (sub(/\\$/, "")) { b = b $0 " "; next } print b $0; b = "" }' "${o%.o}.o.d" | head -1 | tr ' ' '\n' |
        grep -E '^(src|tests)/|^repl\.js' | while IFS= read -r h; do [ "$h" -nt "$o" ] && echo "$h"; done | head -1)
      [ -z "$stale" ] || refuse "$o is older than $stale: rebuild"
    done < "$w/objs"
  fi
  { printf 'V\t%s\t%s\t%s\nR\t%s\n' "$CTK_VERSION" "$t" "$ENG_BUILD" "$ch"; cat "$w/body"; printf 'Z\t%s\n' "$(grep -c . < "$w/body")"; } > "$rec.tmp.$$" &&
    mv "$rec.tmp.$$" "$rec"
  rm -rf "$w"
}

cmd_keys() {
  w=$(mktemp -d "$CTK_WORK/keys.XXXXXX") || exit 1
  cat > "$w/in"
  : > "$w/ch"
  cut -f1 "$w/in" | while IFS= read -r t; do
    if [ -s "$CTK_WORK/c/$t" ]; then printf '%s\n' "$CTK_WORK/c/$t"; fi
  done > "$w/cfiles"
  if [ -s "$w/cfiles" ]; then tr '\n' '\0' < "$w/cfiles" | xargs -0 shasum | awk '{ n = split(substr($0, 43), a, "/"); print a[n] "\t" substr($1, 1, 16) }' > "$w/ch"; fi
  cut -f1 "$w/in" | while IFS= read -r t; do
    if [ -s "$CTK_WORK/r/$t" ] && js_driven "$CTK_WORK/r/$t"; then printf '%s\n' "$t"; fi
  done > "$w/js"
  env | grep -E '^(CC|CF|CFLAGS|LDFLAGS|OPENSSL[A-Z_]*|SOURCE_DATE_EPOCH|ISWEEP_[A-Z_]+|OOM_[A-Z_]+|(ASAN|UBSAN|LSAN|TSAN)_OPTIONS|POOL_[A-Z_]+|DYNA?_[A-Z0-9_]+)=' |
    grep -vE '^(DYNA_LOG|DYNA_TEST_[A-Z0-9_]+)=' | sort | "$AWK" -v root="$CTK_ROOT" '{ while ((i = index($0, root)) > 0) $0 = substr($0, 1, i - 1) "." substr($0, i + length(root)); print }' > "$w/env"
  env > "$w/allenv"
  "$AWK" -F'\t' -v root="$CTK_ROOT" -v cwd="$CTK_ROOT" -v deps="$CTK_DEPS" -v out="$w" -v mode="$ENG_BUILD" -v ver="$CTK_VERSION" \
    -v tool="$CTK_TOOL" -v js="$CTK_JS" -v q="'" "$norm_awk"'
  function quote(s) { gsub(q, q "\\" q q, s); return q s q }
  function strip(s,   i) { while ((i = index(s, root)) > 0) s = substr(s, 1, i - 1) "." substr(s, i + length(root)); return s }
  function lines(cmd,   l, s) { if (cmd in memo) return memo[cmd]; s = ""; while ((cmd | getline l) > 0) s = s l "\n"; close(cmd); return memo[cmd] = s }
  function whole(f,   l, s, r) { if (f in wmemo) return wmemo[f]; s = ""; while ((r = (getline l < f)) > 0) s = s l "\n"; close(f); if (r < 0) s = "\001"; return wmemo[f] = s }
  function isfile(p,   x, r) { if (!(p in fmemo)) { r = (getline x < p); if (r >= 0) close(p); fmemo[p] = r >= 0 } return fmemo[p] }
  function isthere(p) { return system("test -e " quote(p)) == 0 }
  function keep(l, g,   a, n, i, b, s) { n = split(l, a, "\n"); s = ""; for (i = 1; i <= n; i++) { if (a[i] == "") continue; b = a[i]; sub(/^.*\//, "", b); if (b in fb || (g && b ~ /\.c$/ && b !~ /\.inc\.c$/)) s = s a[i] "\n" } return s }
  function file(p) { if (!isfile(p)) { gone = p; return } if (!(p in inm)) { inm[p] = 1; man[++nm] = "H\t" p } }
  function files(cmd,   a, n, i) { n = split(lines(cmd), a, "\n"); for (i = 1; i < n; i++) file(a[i]) }
  function rules(mk,   l, tgt) {
    if (mk in rmemo) return rmemo[mk]
    while ((getline l < mk) > 0) {
      if (l ~ /^[^ \t][^:]*\.o: /) { tgt = l; sub(/: .*/, "", tgt) }
      else if (tgt != "" && l ~ /-c -o \$@ \$</) { sub(/^\t@/, "", l); cmdof[tgt] = strip(l) }
    }
    close(mk); return rmemo[mk] = 1
  }
  function object(o,   dfile, text, first, i, p, r, odir, n, a, phony) {
    split(o, a, "/"); odir = a[1] == ".obj" ? a[1] "/" a[2] : a[1]
    rules(odir "/rules.mk")
    if (!(o in cmdof)) { bad = 1; return }
    man[++nm] = "O\t" o "\t" cmdof[o]
    dfile = substr(o, 1, length(o) - 2) ".o.d"
    text = whole(dfile); if (text == "\001") { bad = 1; return }
    gsub(/\\\n/, " ", text); first = substr(text, 1, index(text, "\n") - 1); deps_of(first)
    phony = 0; n = split(text, a, "\n"); for (i = 2; i <= n; i++) if (a[i] ~ /:$/) phony++
    if (ndep < 1 || phony != ndep - 1) { bad = 1; return }
    for (i = 1; i <= ndep; i++) {
      p = norm(dep[i]); r = rel(p)
      if (r == "") continue
      if (r == ".obj/repl_src.inc") r = "repl.js"
      if (r ~ /^\.obj/) { bad = 1; continue }
      file(r)
    }
    if (!(odir in flagdone)) { flagdone[odir] = 1; man[++nm] = "flags\t" odir "\t" strip(whole(odir "/flags.env")); man[++nm] = "objs\t" odir "\t" whole(odir "/objs.list") }
  }
  FILENAME == ARGV[1] { chash[$1] = $2; next }
  FILENAME == ARGV[2] { isjs[$1] = 1; next }
  FILENAME == ARGV[3] { envs = envs $0 "\n"; next }
  FILENAME == ARGV[4] { e = index($0, "="); if (e) envv[substr($0, 1, e - 1)] = substr($0, e + 1); next }
  {
    t = $1; v1 = $2
    if (t == "test-bc-census" || !(t in chash)) { print t "\t" v1; next }
    if (t in isjs) { print t "\t" v1 "-js" js; next }
    rec = deps "/" t ".rec"
    text = whole(rec); n = split(text, L, "\n")
    split(L[1], h, "\t"); split(L[2], rh, "\t"); split(n > 1 ? L[n - 1] : "", z, "\t")
    if (text == "\001" || h[1] != "V" || h[2] != ver || h[3] != t || h[4] != mode || rh[1] != "R" || rh[2] != chash[t] ||
        z[1] != "Z" || z[2] !~ /^[0-9]+$/ || z[2] + 0 != n - 4) { print t "\t" v1; next }
    if (L[3] ~ /^J\t/) { print t "\t" v1 "-js" js; next }
    split("", man); split("", inm); split("", flagdone); nm = 0; gone = ""; bad = 0
    man[++nm] = "ctk\t" ver "\t" t "\t" mode "\t" chash[t] "\t" tool
    man[++nm] = "env\t" envs
    nb = n - 2
    split("", fb)
    split("", cdir)
    for (i = 3; i <= nb; i++) if (substr(L[i], 1, 1) == "F" || substr(L[i], 1, 1) == "X") { b = substr(L[i], 3); if (b ~ /\.c$/ && sub(/\/[^\/]*$/, "", b)) cdir[b] = 1; b = substr(L[i], 3); sub(/^.*\//, "", b); fb[b] = 1 }
    for (i = 3; i <= nb; i++) {
      k = substr(L[i], 1, 1); p = substr(L[i], 3)
      if (substr(L[i], 2, 1) != "\t" || p == "") { bad = 1; continue }
      if (k == "F" || k == "X") file(p)
      else if (k == "N") man[++nm] = "N\t" p "\t" (isthere(p) ? 1 : 0)
      else if (k == "E") { if (p !~ /^(TMPDIR|HOME|PATH|PWD|OLDPWD|USER|SHELL|ROOT|NCPU|SHLVL|LOGDIR|DEV_BUILD_J|DYNA_LOG|CTEST_[A-Z0-9_]+|ENG_[A-Z_]+|DYNA_TEST_[A-Z0-9_]+|BOUNDED_RUN_MARKER)$/) man[++nm] = "E\t" p "\t" ((p in envv) ? strip(envv[p]) : "\002") }
      else if (k == "T") { man[++nm] = "T\t" p; files("find " quote(p) " -type f ! -name .DS_Store 2>/dev/null | sort") }
      else if (k == "D") { man[++nm] = "D\t" p; files("find " quote(p) " -type f ! -name .DS_Store ! -name \"*.[chm]\" ! -name \"*.js\" ! -name \"*.mjs\" ! -name \"*.md\" ! -name \"*.so\" ! -name \"*.o\" 2>/dev/null | sort") }
      else if (k == "G") { man[++nm] = "G\t" p; files("for f in " p "; do [ -f \"$f\" ] && printf \"%s\\n\" \"$f\"; done; :") }
      else if (k == "L") {
        if (p == ".") man[++nm] = "L\t.\t" keep(lines("find . -maxdepth 1 -name \"*.h\" | sort"))
        else if (p ~ /^src(\/|$)/) man[++nm] = "L\t" p "\t" lines("find " quote(p) " -maxdepth 1 -type d 2>/dev/null | sort") keep(lines("find " quote(p) " -maxdepth 1 \\( -name \"*.[ch]\" -o -name \"*.inc\" \\) 2>/dev/null | sort"), (p in cdir) && p ~ /^src\/(core\/[^\/]+|builtins)$/)
        else man[++nm] = "L\t" p "\t" keep(lines("find " quote(p) " -maxdepth 1 \\( -name \"*.h\" -o -name \"*.inc\" \\) 2>/dev/null | sort"))
      }
      else if (k == "O") object(p)
      else bad = 1
    }
    if (bad) { print t "\t" v1; next }
    if (gone != "") { print t "\tgone-" v1; next }
    f = out "/m." t
    printf "" > f
    for (i = 1; i <= nm; i++) print man[i] > f
    close(f); print t "\t@"
  }' "$w/ch" "$w/js" "$w/env" "$w/allenv" "$w/in" > "$w/first"
  cat "$w"/m.* 2> /dev/null | sed -n 's/^H	//p' | sort -u > "$w/h"
  : > "$w/stale"
  if [ -n "${CTK_MARK:-}" ] && [ -f "$CTK_MARK" ]; then
    export CTK_MARK
    { cat "$w/h"; cat "$w"/m.* 2> /dev/null | sed -n 's/^L	\([^	]*\)	.*/\1/p'; } | grep -v '^src/fuzz/corpus_' | grep -vx '\.' |
      tr '\n' '\0' | xargs -0 sh -c '[ $# -eq 0 ] || find "$@" -maxdepth 0 -cnewer "$CTK_MARK" 2>/dev/null' _ > "$w/stale"
    cat "$w"/m.* 2> /dev/null | sed -n 's/^[TD]	\([^	]*\)$/\1/p' | grep -v '^src/fuzz/corpus_' |
      tr '\n' '\0' | xargs -0 sh -c '[ $# -eq 0 ] || find "$@" -type d -cnewer "$CTK_MARK" 2>/dev/null' _ >> "$w/stale"
    if [ -s "$w/stale" ]; then
      echo "ctest-key: inputs changed while the target ran, keeping the v1 key: $(head -3 "$w/stale" | tr '\n' ' ')" >&2
      cat "$w/in"; rm -rf "$w"; return 0
    fi
  fi
  : > "$w/sums"
  if [ -s "$w/h" ]; then tr '\n' '\0' < "$w/h" | xargs -0 shasum > "$w/sums"; fi
  : > "$w/k"
  if ls "$w"/m.* > /dev/null 2>&1; then
    "$AWK" -v out="$w" 'FILENAME == ARGV[1] { s[substr($0, 43)] = substr($0, 1, 40); next }
      FNR == 1 { if (f != "") close(f); n = split(FILENAME, a, "/"); f = out "/h." substr(a[n], 3) }
      /^H\t/ { p = substr($0, 3); $0 = "F\t" p "\t" s[p] } { print > f }' "$w/sums" "$w"/m.*
    shasum "$w"/h.* | awk '{ n = split(substr($0, 43), a, "/"); print substr(a[n], 3) "\tk2-" substr($1, 1, 16) }' > "$w/k"
    if [ -n "${CTK_DUMP:-}" ]; then mkdir -p "$CTK_DUMP"; for f in "$w"/h.*; do cp "$f" "$CTK_DUMP/${f##*/h.}"; done; fi
  fi
  : > "$w/f"
  for h in "$w"/h.*; do
    [ -f "$h" ] || continue
    t=${h##*/h.}
    [ -f "$CTK_DEPS/$t.names" ] && printf '%s\t%s\t%s\n' "$t" "$h" "$CTK_DEPS/$t.names" >> "$w/f"
  done
  : > "$w/k3"
  if [ -s "$w/f" ]; then
    if (cd "$CTK_ROOT" && ./dynajs tools/coverage-map.js ckeys < "$w/f") > "$w/k3all"; then
      while IFS="$TAB" read -r t k3; do
        [ "${CTK_FKEY:-}" = "$t" ] && printf '%s\n' "$k3" > "$CTK_DEPS/$t.fkey"
        if [ -f "$CTK_DEPS/$t.fkey" ] && [ "$(cat "$CTK_DEPS/$t.fkey")" = "$k3" ]; then printf '%s\t%s\n' "$t" "$k3" >> "$w/k3"; fi
      done < "$w/k3all"
    else echo "ctest-key: no function-level keys (coverage-map ckeys failed)" >&2; fi
  fi
  "$AWK" -F'\t' 'FILENAME == ARGV[1] { f[$1] = $2; next } FILENAME == ARGV[2] { k[$1] = $2; next }
    { v = $2; if (v == "@") v = ($1 in f) ? f[$1] : k[$1]; print $1 "\t" v }' "$w/k3" "$w/k" "$w/first"
  rm -rf "$w"
}

sub=${1:-}
[ $# -gt 0 ] && shift
case $sub in
  cc) cmd_cc "$@" ;;
  closure) cmd_closure "$@" ;;
  record) cd "$CTK_ROOT" && cmd_record "$@" ;;
  keys) cd "$CTK_ROOT" && cmd_keys ;;
  *) echo "usage: ctest-key.sh cc|closure|record|keys (driven by tests/ctest/run.sh)" >&2; exit 2 ;;
esac
