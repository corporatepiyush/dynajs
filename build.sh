#!/usr/bin/env bash
# ./build.sh [release|core|san|gcc|analyze|fuzz|all|clean]   (default all: clang release, then GCC (-Werror, .obj-gcc/dynajs) and ASan in parallel; the analyzer runs first)
#   core:    ./dynajs-core (DYNA_TIER=core slim binary; add WITH_DATA=1 WITH_NET_EXTRA=1 WITH_MEDIA=1 for opt-in packs)
#   analyze: GCC -fanalyzer over every object (tools/gcc-analyzer.sh [baseline|force] FILE.c...; ./build.sh analyze [baseline|force] FILE.c...); MANDATORY before release and all (analyze_gate): a finding outside tools/gcc-analyzer-baseline.tsv fails the build
#   release: ./dynajs ./libdynajs.a from src/**/*.c (+ repl.js -> .obj/repl_src.inc, a C string the REPL evaluates), -Werror + probed hardening, parallel, incremental
#   san:     .obj-san/dynajs, the same sources under ASan+UBSan, proven instrumented (macOS: clang, SAN_CC=; the GCC ASan runtime hangs on aarch64-apple-darwin)
#   fuzz:    .obj-fuzz/bin/fuzz_* libFuzzer targets from src/fuzz/*.c over the same sources, ASan+UBSan+coverage (needs a clang with libFuzzer; FUZZ_CC, default Homebrew llvm);
#            a harness with "#define FZ_COVER_ENGINE" links libfuzzeng.a: coverage only on the JS engine, the rest ASan+UBSan (.obj-fuzz-nc)
# Env: J=jobs CC=compiler (default: clang, the fast tail-call interpreter; GCC: CC=$(sh tools/cc-gcc.sh) ./build.sh) KEEP_GOING=1 (every compile error in one pass) WERROR=0 DYNA_TIER=full|core WITH_DATA=1 WITH_NET_EXTRA=1 WITH_MEDIA=1 IO_URING=1 SDL3=1 RAYLIB=1 UI=1 EXTRA_CFLAGS=... EXTRA_LDFLAGS=...
# No tests live here: the coding agent runs the suites a change affects (CLAUDE.md).
# With bash >= 5 and DYNA_LOG set or .agent-work present, logs START/END of the mode to that one log (default .agent-work/test.log).
set -euo pipefail
cd "$(dirname "$0")"
if [ "${BASH_VERSINFO[0]:-3}" -ge 5 ] && { [ -n "${DYNA_LOG:-}" ] || [ -d .agent-work ]; }; then
  DYNA_LOG=${DYNA_LOG:-$PWD/.agent-work/test.log}
  dlog(){ local t=$EPOCHREALTIME IFS=$'\t'; local u=${t#*.}; printf '%(%F %T)T.%s\t%s\n' "${t%.*}" "${u:0:3}" "$*" >> "$DYNA_LOG" 2>/dev/null || true; }
else
  dlog(){ :; }
fi
echo "== $(date '+%F %T') START build ${1:-all}"
B0=$SECONDS; dlog build START "${1:-all}"
trap 'rc=$?; dlog build END "${1:-all}" "$([ $rc = 0 ] && echo PASS || echo FAIL rc=$rc)" "$((SECONDS-B0))s"; echo "== $(date "+%F %T") END build rc=$rc $((SECONDS-B0))s"' EXIT
OS=$(uname -s); ARCH=$(uname -m)
[ "$OS" = Darwin ] && export ZERO_AR_DATE=1
J=${J:-$( (sysctl -n hw.ncpu || nproc) 2>/dev/null)}
[ "${1:-all}" = san ] && [ "$OS" = Darwin ] && CC=${CC:-${SAN_CC:-clang}}
CC=${CC:-$(sh tools/cc-default.sh)}
[ -n "$CC" ] || exit 1
echo "build: CC=$CC ($($CC --version 2>/dev/null | head -1))"
[ "${KEEP_GOING:-0}" = 1 ] && export MAKEFLAGS="${MAKEFLAGS:-}k"
VERSION=$(cat VERSION)
DEP_SQLITE_MIN=3.55.0
DEP_OPENSSL_SERIES=3.5
DEP_SDL3_MIN=3.4.22
DEP_RAYLIB_MIN=6.2
BREWPC=""
pc(){ PKG_CONFIG_PATH="${PKG_CONFIG_PATH:-}:$BREWPC" pkg-config "${@:2}"; }
need(){ pc "$1" --atleast-version="$3" "$2" || { echo "build: needs $2 >= $3 via pkg-config (brew install ${1%@*})"; exit 1; }; }
RPATHS_USER=""
RPATHS_BREW=""
opt(){
  local l d p
  DEFS="$DEFS $2 $(pc "$1" --cflags "${@:3}" | sed 's/-I/-isystem /g')"
  l=$(pc "$1" --libs "${@:3}")
  LIBS="$LIBS $l"
  if [ "$OS" = Linux ]; then
    for d in $l; do
      case $d in
        -L/lib|-L/lib/*|-L/lib64|-L/lib64/*|-L/usr/lib|-L/usr/lib/*|-L/usr/lib64|-L/usr/lib64/*) ;;
        -L/*)
          p=${d#-L}
          case $p in
            */.brew/*|*/linuxbrew/*) case " $RPATHS_BREW " in *" -Wl,-rpath,$p "*) ;; *) RPATHS_BREW="$RPATHS_BREW -Wl,-rpath,$p" ;; esac ;;
            *) case " $RPATHS_USER " in *" -Wl,-rpath,$p "*) ;; *) RPATHS_USER="$RPATHS_USER -Wl,-rpath,$p" ;; esac ;;
          esac ;;
      esac
    done
  fi
}

flags(){
  local probes p t fl= lf=
  t=$(mktemp -d)
  for p in openssl@3.5 sqlite zstd brotli sdl3 raylib; do (command -v brew >/dev/null && echo "$(brew --prefix --installed "$p" 2>/dev/null)/lib/pkgconfig" > "$t/$p") & done; wait
  for p in openssl@3.5 sqlite zstd brotli sdl3 raylib; do BREWPC="$BREWPC:$(cat "$t/$p" 2>/dev/null || true)"; done
  probes="-fstack-protector-strong -fstack-clash-protection -ftrivial-auto-var-init=zero -fno-delete-null-pointer-checks -fstrict-flex-arrays=2 -fzero-call-used-regs=used-gpr -Wshadow -Wcast-qual -Wpointer-arith -Wvla -Wformat=2 -Wformat-security -Wformat-overflow=2 -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wdate-time -Wswitch-enum -Wdouble-promotion"
  [ "$ARCH" = x86_64 ] && probes="$probes -fcf-protection=full"
  case $ARCH in arm64|aarch64) probes="$probes -mbranch-protection=standard" ;; esac
  case "$($CC --version)" in *clang*) ;; *) probes="$probes -Wuse-after-free=3 -Wdangling-pointer=2 -Wtrampolines -Wstringop-overflow=4 -Wformat-overflow=2 -Wduplicated-cond -Wduplicated-branches -fharden-compares -fharden-conditional-branches -fzero-init-padding-bits=all" ;; esac
  [ "$OS" = Linux ] && case "$($CC --version)" in *clang*) ;; *) probes="$probes -fPIE -Wl,-pie -Wl,-z,separate-code" ;; esac
  [ "$OS" = Linux ] && probes="$probes -Wl,-z,relro,-z,now -Wl,-z,noexecstack -Wl,--as-needed"
  for p in $probes; do (echo 'int main(void){return 0;}' | $CC -Werror $p -x c -o /dev/null - 2>/dev/null && touch "$t/ok$p") & done; wait
  for p in $probes; do [ -e "$t/ok$p" ] && case $p in -Wl*) lf="${lf:+$lf }$p" ;; *) fl="${fl:+$fl }$p" ;; esac; done
  WARN="-Wall -Wextra -Wno-sign-compare -Wno-missing-field-initializers -Wno-unused-parameter -Wundef -Wuninitialized -Wunused -Wwrite-strings -Wchar-subscripts"
  [ "${WERROR:-1}" = 0 ] || WARN="$WARN -Werror"
  WARN="$WARN -funsigned-char"
  case "$($CC --version)" in *clang*) ;; *) WARN="$WARN" ;; esac
  H1= T3=; hp="-ffp-contract=off -ffile-prefix-map=.=."
  case "$($CC --version)" in *clang*) hp="-Wshorten-64-to-32 -Wimplicit-int-conversion -Wsign-conversion -Wsign-compare -Wcast-align -Wcomma -Wassign-enum -Wmissing-variable-declarations -Wnull-dereference -Wunreachable-code-aggressive -Warray-bounds -Wthread-safety -Wnullability-completeness -fstrict-flex-arrays=3 $hp" ;; *) if [ "$OS" = Linux ]; then hp="$hp -fharden-control-flow-redundancy"; fi ;; esac
  for p in $hp; do (echo 'int main(void){return 0;}' | $CC -Werror $p -x c -o /dev/null - 2>/dev/null && touch "$t/h${p//\//_}") & done; wait
  for p in $hp; do [ -e "$t/h${p//\//_}" ] && H1="${H1:+$H1 }${p/#-ffile-prefix-map=.=./-ffile-prefix-map=$PWD=.}"; done
  p="-fsanitize=bounds,object-size,shift,integer-divide-by-zero,null,return,unreachable,vla-bound -fsanitize-trap=all"
  echo 'int main(void){return 0;}' | $CC -Werror $p -x c -o "$t/t3" - 2>/dev/null && T3=$p
  HROWS=; if [ -f tools/harden.tsv ]; then while IFS=$'\t' read -r m p x; do case $m in ''|module|'#'*) continue ;; esac; for s in $x; do HROWS="$HROWS $s=$p"; done; done < tools/harden.tsv; fi
  [ "$(pc openssl@3.5 --modversion openssl | cut -d. -f1-2)" = "$DEP_OPENSSL_SERIES" ] || { echo "build: needs OpenSSL $DEP_OPENSSL_SERIES.x via pkg-config (brew install openssl@3.5)"; exit 1; }
  need sqlite sqlite3 "$DEP_SQLITE_MIN"
  DEFS="-D_GNU_SOURCE -DCONFIG_VERSION=\"$VERSION\" -DCONFIG_PROP_HASH_MIX -DCONFIG_LITERAL_BOILERPLATE=1 -DCONFIG_FAST_PROP_TEARDOWN=1 -DCONFIG_NATIVE_MODULES"
  ALL_MODS="random compress async net netip http grpc dns proxy metrics sqlite sql postgres mysql redis mqtt nats otel smtp imap pop3 webauthn fido smpp s3 ftp mmapds lexparse ml simd file semver cron jobqueue fts mesh kv bytes crypto matcher encoding time mathx ts image audio canvas transformer pdf csv dataframe arrow parquet uuid otp config log url term args validate json schema xml yaml decimal vserialize docdb html sys pty posix scrape oauth2 bench test llm svg webrtc vec ssh sftp wireguard protobuf asn1 dkim nlp nn unicode vm ffi email"
  CORE_MODS="file sys net netip http sqlite json csv yaml config args term pty posix log metrics matcher unicode time validate schema compress crypto random async bytes encoding url uuid semver cron html bench test xml vserialize vm"
  DATA_MODS="kv fts vec dataframe arrow parquet ml mmapds lexparse docdb mathx ts nlp nn transformer simd sql jobqueue decimal"
  NETX_MODS="ssh sftp wireguard mesh grpc postgres mysql redis mqtt nats otel s3 webrtc ftp smtp imap pop3 dkim smpp dns proxy scrape oauth2 webauthn fido otp llm asn1 protobuf"
  MEDIA_MODS="image audio canvas svg pdf"
  if [ "${DYNA_TIER:-full}" = core ]; then
    ACTIVE_MODS="$CORE_MODS"
    [ "${WITH_DATA:-0}" = 1 ] && ACTIVE_MODS="$ACTIVE_MODS $DATA_MODS"
    [ "${WITH_NET_EXTRA:-0}" = 1 ] && ACTIVE_MODS="$ACTIVE_MODS $NETX_MODS"
    [ "${WITH_MEDIA:-0}" = 1 ] && ACTIVE_MODS="$ACTIVE_MODS $MEDIA_MODS"
  else
    ACTIVE_MODS="$ALL_MODS"
  fi
  for m in $ACTIVE_MODS; do
    { [ -f "src/dyna-$m.c" ] || [ -d "src/modules/$m" ]; } && DEFS="$DEFS -DCONFIG_NATIVE_MODULE_$(echo "$m" | tr a-z A-Z)"
  done
  $CC -o /dev/null src/compat/test-closefrom.c 2>/dev/null && DEFS="$DEFS -DHAVE_CLOSEFROM"
  [ "$OS-$ARCH" = Darwin-arm64 ] && DEFS="$DEFS -DCONFIG_SYSTEMLIBM"
  if case "$($CC --version)" in *clang*) true ;; *) false ;; esac && $CC -O2 -Werror -o "$t/p" tools/tcprobe/caller.c tools/tcprobe/callee.c tools/tcprobe/ext.c 2>/dev/null && [ "$("$t/p")" = 48 ]; then DEFS="$DEFS -DCONFIG_TAILCALL_INTERP=1"; fi; rm -rf "$t"
  LIBS="-lm -lpthread -ldl"
  opt openssl@3.5 "-DCONFIG_OPENSSL -DCONFIG_TLS" openssl; opt sqlite -DCONFIG_SQLITE sqlite3
  if pc zstd --exists libzstd; then opt zstd -DCONFIG_ZSTD libzstd; fi
  if [ "$OS" = Darwin ]; then LIBS="$LIBS -lcompression -framework IOKit -framework CoreFoundation"; elif pc brotli --exists libbrotlienc libbrotlidec; then opt brotli -DCONFIG_BROTLI libbrotlienc libbrotlidec; fi
  [ "${IO_URING:-0}" = 1 ] && { DEFS="$DEFS -DCONFIG_IO_URING"; LIBS="$LIBS -luring"; }
  [ "${SDL3:-0}" = 1 ] && { need sdl3 sdl3 "$DEP_SDL3_MIN"; opt sdl3 -DCONFIG_SDL3 sdl3; }
  [ "${RAYLIB:-0}" = 1 ] && { need raylib raylib "$DEP_RAYLIB_MIN"; opt raylib -DCONFIG_RAYLIB raylib; }
  [ "${UI:-0}" = 1 ] && { tools/fetch-ui-deps.sh --check >/dev/null || { echo "build: UI=1 needs third_party/ui: tools/fetch-ui-deps.sh"; exit 1; }; DEFS="$DEFS -DCONFIG_UI -isystem third_party/ui/stb -isystem third_party/ui/fonts"; }
  CF="-g -std=gnu17 -fwrapv -ffp-contract=off -O2 $WARN $fl $DEFS -I. -Isrc ${EXTRA_CFLAGS:-}"
  LDF="-g -rdynamic $lf$RPATHS_USER$RPATHS_BREW"
  [ -z "${EXTRA_LDFLAGS:-}" ] || LDF="$LDF $EXTRA_LDFLAGS"
}

sources(){
  local x=(! -path 'src/modules/sdl/*' ! -path 'src/modules/raylib/*' ! -path 'src/modules/ui/*' ! -name dyn-ui.c ! -name dyna-ui-sdl.c ! -name dyna-ui-raylib.c ! -name dyna-uring.c)
  [ "${IO_URING:-0}" = 1 ] && x=("${x[@]/dyna-uring.c/-}")
  [ "${SDL3:-0}" = 1 ] && x=("${x[@]/src\/modules\/sdl\/\*/-}")
  [ "${RAYLIB:-0}" = 1 ] && x=("${x[@]/src\/modules\/raylib\/\*/-}")
  [ "${UI:-0}" = 1 ] && { x=("${x[@]/src\/modules\/ui\/\*/-}"); x=("${x[@]/dyn-ui.c/-}"); }
  [ "${UI:-0}${SDL3:-0}" = 11 ] && x=("${x[@]/dyna-ui-sdl.c/-}")
  [ "${UI:-0}${RAYLIB:-0}" = 11 ] && x=("${x[@]/dyna-ui-raylib.c/-}")
  if [ "${DYNA_TIER:-full}" = core ]; then
    local m
    for m in $ALL_MODS; do
      case " $ACTIVE_MODS " in
        *" $m "*) ;;
        *) x+=(! -path "src/modules/$m/*" ! -name "dyna-$m.c") ;;
      esac
    done
    [ "${WITH_MEDIA:-0}" = 1 ] || x+=(! -path 'src/core/audiok/*' ! -path 'src/core/canvask/*' ! -path 'src/core/imgk/*' ! -path 'src/core/pdfk/*' ! -path 'src/core/svg/*')
    [ "${WITH_NET_EXTRA:-0}" = 1 ] || x+=(! -path 'src/core/crawlkit/*' ! -path 'src/core/ctapk/*' ! -path 'src/core/dkim/*' ! -path 'src/core/ftpk/*' ! -path 'src/core/grpck/*' ! -path 'src/core/imapk/*' ! -path 'src/core/mailk/*' ! -path 'src/core/meshk/*' ! -path 'src/core/mqttk/*' ! -path 'src/core/mysqlk/*' ! -path 'src/core/natsk/*' ! -path 'src/core/otelk/*' ! -path 'src/core/pop3k/*' ! -path 'src/core/s3k/*' ! -path 'src/core/smppk/*' ! -path 'src/core/webauthnk/*')
    [ "${WITH_DATA:-0}" = 1 ] || x+=(! -path 'src/core/arrowk/*' ! -path 'src/core/decnum/*' ! -path 'src/core/docdb/*' ! -path 'src/core/fstk/*' ! -path 'src/core/ftsk/*' ! -path 'src/core/graphk/*' ! -path 'src/core/kv/*' ! -path 'src/core/lak/*' ! -path 'src/core/mlk/*' ! -path 'src/core/mmapds/*' ! -path 'src/core/nnk/*' ! -path 'src/core/parquetk/*' ! -path 'src/core/sketchk/*' ! -path 'src/core/tensork/*' ! -path 'src/core/textk/*' ! -path 'src/core/trfk/*' ! -path 'src/core/tsk/*' ! -path 'src/core/vec/*')
  fi
  find src -name '*.c' ! -name '*.inc.c' ! -path 'src/compat/*' ! -path 'src/fuzz/*' ! -name dyna-repl.c ! -name dyna-cli.c "${x[@]}" | sort
}
track(){
  local n=${1#src/}
  case $n in modules/*/*) n=dyna-${n#modules/}; n=${n%%/*}.c ;; core/*/*) n=dyn-${n#core/}; n=${n%%/*}.c ;; *) n=${n##*/} ;; esac
  case $n in dyna-nat.c) ;; dyna-aio.c|dyna-aio-uring.c|dyna-evloop.c|dyn-pool.c|dyn-timer.c) echo "-DDYN_TRK_PLUMBING -include src/dyna-track.h" ;; dyna-*.c|dyn-*.c) echo "-include src/dyna-track.h" ;; esac
}

hflags(){
  local r; HF=
  for r in $HROWS; do case $1 in "${r%=*}"*) HF=$H1; [ "${r##*=}" = T3 ] && [ "$2" = .obj/release ] && [ -n "$T3" ] && HF="$HF $T3"; return 0 ;; esac; done
}
hstamp(){
  local st=$1/${2%.c}.hf cur= dep=
  [ -n "$HF" ] || [ -e "$st" ] || return 0
  [ -e "$st" ] && { IFS= read -r cur < "$st" || true; }
  [ -e "$st" ] && [ "$cur" = "$HF" ] || { mkdir -p "$(dirname "$st")"; printf '%s\n' "$HF" > "$st"; }
  dep="$1/${2%.c}.o: $st"
  [ -e "$st.d" ] && { IFS= read -r cur < "$st.d" || true; }
  [ "$cur" = "$dep" ] || printf '%s\n' "$dep" > "$st.d"
}

compile(){
  local O=$1 cf=$2 extra_main=$3 sig s mk srcs
  srcs=$(sources)
  sig=$( { $CC --version | head -1; echo "$cf $LDF $LIBS"; } | cksum)
  [ "$(cat "$O/.sig" 2>/dev/null)" = "$sig" ] || { rm -rf "$O"; mkdir -p "$O"; echo "$sig" > "$O/.sig"; }
  printf "CC=%q\nCF=%q\nLDF=%q\nLIBS=%q\nH1=%q\nT3=%q\n" "$CC" "$cf" "$LDF" "$LIBS" "$H1" "$T3" > "$O/flags.env"
  mk="$O/rules.mk"
  { printf 'all:'; for s in $srcs $extra_main; do printf ' %s/%s.o' "$O" "${s%.c}"; done; printf '\n-include $(shell find %s -name "*.d")\n' "$O"
    for s in $srcs $extra_main; do
      hflags "$s" "$O"; hstamp "$O" "$s"
      printf '%s/%s.o: %s%s\n\t@mkdir -p $(@D)\n\t@echo "  CC %s"\n\t@%s %s %s%s -MMD -MP -MF $@.d -c -o $@ $<\n' "$O" "${s%.c}" "$s" "" "$s" "$CC" "${cf//\"/\\\"}" "$(track "$s")" "${HF:+ $HF}"
    done; } > "$mk"
  make -s -j"$J" -f "$mk" all
  OBJS=$(for s in $srcs; do printf '%s/%s.o ' "$O" "${s%.c}"; done)
  [ "$(cat "$O/objs.list" 2>/dev/null)" = "$OBJS" ] || echo "$OBJS" > "$O/objs.list"
}

link(){ local log; log=$(mktemp); "$@" 2>"$log" || { cat "$log"; rm -f "$log"; exit 1; }; if grep -i 'warning:' "$log"; then rm -f "$log"; echo "build: link warnings are errors"; exit 1; fi; rm -f "$log"; }

repl_src(){ mkdir -p .obj; { echo 'static const char dyna_repl_src[] ='; sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$/\\n"/' repl.js; echo ';'; } > .obj/repl_src.inc.new; if cmp -s .obj/repl_src.inc.new .obj/repl_src.inc; then rm -f .obj/repl_src.inc.new; else mv .obj/repl_src.inc.new .obj/repl_src.inc; fi; }

fresh(){ local out=$1; shift; [ -x "$out" ] && [ -z "$(find "$@" \( -name '*.o' -o -name '*.c' -o -name '*.h' -o -name '*.js' -o -name objs.list \) -newer "$out" -print -quit)" ]; }

release(){
  local O=.obj/release
  repl_src
  local CF="$CF -D_FORTIFY_SOURCE=3 -I.obj"; compile "$O" "$CF" "src/dyna-cli.c src/dyna-repl.c"
  fresh dynajs "$O" && { echo "build: release up to date (./dynajs)"; return; }
  rm -f libdynajs.a; ar rcs libdynajs.a $OBJS
  link $CC $LDF -o dynajs "$O/src/dyna-cli.o" "$O/src/dyna-repl.o" $OBJS $LIBS
  ./dynajs -e 'import("dyna:file")' >/dev/null || { echo "build: ./dynajs cannot load dyna:* modules"; exit 1; }
  echo "build: release ok (./dynajs)"
}

san(){
  local O=.obj-san s="-fsanitize=address,undefined -fno-omit-frame-pointer"
  repl_src
  local LDF="$LDF $s"; compile "$O" "$CF $s -I.obj" "src/dyna-cli.c src/dyna-repl.c"
  fresh "$O/dynajs" "$O" && { echo "build: san up to date ($O/dynajs)"; return; }
  link $CC $LDF -o "$O/dynajs" "$O/src/dyna-cli.o" "$O/src/dyna-repl.o" $OBJS $LIBS
  s=$(nm "$O/dynajs"); grep -q __asan_init <<<"$s" && grep -q __ubsan_handle <<<"$s" || { echo "build: $O/dynajs is not instrumented"; exit 1; }
  s=detect_leaks=1
  case "$($CC --version)" in *clang*) ;; *) [ "$OS" = Darwin ] && { s=detect_leaks=0; echo "build: WARN $CC ASan on macOS has no usable LeakSanitizer (its exit-time leak check deadlocks in dyld): smoke without leak check"; } ;; esac
  [ "$s" = detect_leaks=1 ] && ASAN_OPTIONS=$s "$O/dynajs" -e 1 2>&1 | grep -q "detect_leaks is not supported" && { s=; echo "build: WARN $CC ASan has no LeakSanitizer here: smoke without leak check"; }
  ASAN_OPTIONS=$s "$O/dynajs" -e 'import("dyna:csv")' >/dev/null || { echo "build: the sanitizer engine cannot run (or leaks at exit)"; exit 1; }
  echo "build: san ok ($O/dynajs, ASan+UBSan)"
}

gccb(){
  local O=.obj-gcc
  repl_src
  local CF="$CF -D_FORTIFY_SOURCE=3 -I.obj"; compile "$O" "$CF" "src/dyna-cli.c src/dyna-repl.c"
  fresh "$O/dynajs" "$O" && { echo "build: gcc up to date ($O/dynajs)"; return; }
  link $CC $LDF -o "$O/dynajs" "$O/src/dyna-cli.o" "$O/src/dyna-repl.o" $OBJS $LIBS
  "$O/dynajs" -e 'import("dyna:mathx")' >/dev/null || { echo "build: $O/dynajs cannot load dyna:* modules"; exit 1; }
  echo "build: gcc ok ($O/dynajs, $($CC --version | head -1))"
}

fuzz(){
  local O=.obj-fuzz N=.obj-fuzz-nc s="-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer" h n x lib ok=0 bad=0
  compile "$N" "$CF -fsanitize=address,undefined -fno-omit-frame-pointer" ""
  compile "$O" "$CF $s" src/fuzz/fuzz_common.c
  mkdir -p "$O/bin"
  if [ ! -f "$O/libfuzzdyn.a" ] || [ -n "$(find $OBJS "$O/src/fuzz/fuzz_common.o" -newer "$O/libfuzzdyn.a" -print -quit)" ]; then rm -f "$O/libfuzzdyn.a"; ar rcs "$O/libfuzzdyn.a" $OBJS "$O/src/fuzz/fuzz_common.o"; fi
  if [ ! -f "$O/libfuzzeng.a" ] || [ -n "$(find $OBJS $N "$O/src/fuzz/fuzz_common.o" -name "*.o" -newer "$O/libfuzzeng.a" -print -quit)" ]; then rm -f "$O/libfuzzeng.a"; ar rcs "$O/libfuzzeng.a" $(for x in $OBJS; do case ${x#$O/} in (src/dynajs.o|src/engine-*.o|src/builtins/*|src/libregexp.o|src/libunicode.o|src/dtoa.o|src/cutils.o) echo "$x" ;; (*) echo "$N/${x#$O/}" ;; esac; done) "$O/src/fuzz/fuzz_common.o"; fi
  for h in src/fuzz/fuzz_*.c; do
    n=$(basename "$h" .c); [ "$n" = fuzz_common ] && continue
    lib=libfuzzdyn.a; grep -q "^#define FZ_COVER_ENGINE" "$h" && lib=libfuzzeng.a
    if fresh "$O/bin/$n" "$O/src" "$O/objs.list" "$N" src/fuzz; then ok=$((ok+1)); continue; fi
    if $CC $CF -Isrc/core $s -c -o "$O/$n.o" "$h" 2>"$O/$n.log" && $CC $LDF -fsanitize=fuzzer,address,undefined -o "$O/bin/$n" "$O/$n.o" "$O/$lib" $LIBS 2>>"$O/$n.log"; then ok=$((ok+1)); else bad=$((bad+1)); echo "build: fuzz $n failed ($O/$n.log)"; fi
  done
  echo "build: fuzz ok=$ok failed=$bad ($O/bin)"
  [ "$bad" = 0 ]
}

analyzer_files(){ find src -name '*.c' -not -name '*.inc.c' -not -path 'src/fuzz/*' | LC_ALL=C sort; }
# The analyzer is mandatory before a release build: a finding outside tools/gcc-analyzer-baseline.tsv stops the build. A checkout without .agent-work (a tarball, a CI clone,
# the Docker leg) or without GCC skips it loudly; an unchanged tree skips it too (the pass key in .obj/analyzer).
analyze_gate(){
  [ -d .agent-work ] || { echo "build: analyzer SKIPPED (no .agent-work: not a development checkout)"; return 0; }
  local g v
  g=$(sh tools/cc-gcc.sh 2>/dev/null) && v=$("$g" --version 2>/dev/null) && case "$v" in *"Free Software Foundation"*) ;; *) false ;; esac || { echo "build: analyzer SKIPPED LOUDLY (no GCC found: install gcc to run it)"; return 0; }
  mkdir -p .obj; local rc=0; sh tools/gcc-analyzer.sh $(analyzer_files) > .obj/analyzer.log 2>&1 || rc=$?
  tail -n 3 .obj/analyzer.log
  [ "$rc" = 0 ] || { grep -E "^(new|stale)" .obj/analyzer.log | head -20; echo "build: analyzer findings outside the baseline (log .obj/analyzer.log): fix them, or for a proven false positive record them with sh tools/gcc-analyzer.sh baseline FILE.c..., before a release build"; return 1; }
}
core(){
  local O=.obj/core dlf="" dcf=""
  [ "$OS" = Darwin ] && dlf="-Wl,-dead_strip" || { dcf="-ffunction-sections -fdata-sections"; dlf="-Wl,--gc-sections"; }
  repl_src
  local CF="$CF -D_FORTIFY_SOURCE=3 -I.obj $dcf" LDF="$LDF $dlf"
  compile "$O" "$CF" "src/dyna-cli.c src/dyna-repl.c"
  fresh dynajs-core "$O" && { echo "build: core up to date (./dynajs-core)"; return; }
  link $CC $LDF -o dynajs-core "$O/src/dyna-cli.o" "$O/src/dyna-repl.o" $OBJS $LIBS
  ./dynajs-core -e 'Promise.all([import("dyna:http"), import("dyna:sqlite"), import("dyna:term"), import("dyna:file")])' >/dev/null || { echo "build: ./dynajs-core cannot load core modules"; exit 1; }
  echo "build: core ok (./dynajs-core, $(du -h dynajs-core | cut -f1))"
}

case "${1:-all}" in
  release) analyze_gate || exit 1; flags; release ;;
  core)    DYNA_TIER=core; flags; core ;;
  gcc)     CC=$(sh tools/cc-gcc.sh) || exit 1; flags; gccb ;;
  analyze) shift; sh tools/gcc-analyzer.sh "$@" ;;
  san)     flags; san ;;
  fuzz)    CC=${FUZZ_CC:-$(brew --prefix llvm 2>/dev/null)/bin/clang}; WERROR=0; flags; fuzz ;;
  all)     analyze_gate || exit 1; flags; release
           gp=; [ "${NO_GCC:-0}" = 1 ] || { "$0" gcc > .obj/gcc-build.log 2>&1 & gp=$!; }
           if [ "$OS" = Darwin ]; then CC=${SAN_CC:-clang} "$0" san; else san; fi
           if [ -n "$gp" ]; then wait $gp || { cat .obj/gcc-build.log; echo "build: the GCC build failed (the final binary is clang; GCC must stay clean too)"; exit 1; }; grep "build: gcc" .obj/gcc-build.log; fi ;;
  clean)   rm -rf .obj/release .obj/core .obj-san .obj-gcc .obj/repl_src.inc dynajs dynajs-core libdynajs.a ;;
  *)       echo "usage: ./build.sh [release|core|san|gcc|analyze|fuzz|all|clean]"; exit 2 ;;
esac
