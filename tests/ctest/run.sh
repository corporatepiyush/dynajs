#!/usr/bin/env bash
# tests/ctest/run.sh [--san] [list [probes] | so | NAME...] -- the C unit/regression programs (data structures,
# codecs, aio, SIMD, crc/sha hardware paths, engine bytecode safety). Each target compiles its own program with
# its own flags (ASan/UBSan, TSan, variants) and runs it; an exit 77 inside a variant loop means "variant n/a
# here". Recipes moved verbatim from the old build.sh targets; the engine-linked ones (test-aio-tls,
# test-{redis,postgres,dns}-final-sweep, test-net-udp-grave, test-aio-echo, test-io-reactor) link the objects of the last
# ./build.sh release (.obj/release/flags.env + objs.list), and the test-<module>-* churn targets drive ./dynajs.
# --san: link those against .obj-san (./build.sh san) and drive .obj-san/dynajs instead; NAME is required (SAN_TARGETS below lists the targets --san changes; every other recipe is already ASan/UBSan).
# test-net-hooks-leak: .obj-san/dynajs with detect_leaks=1 on three fetching Workers; FAIL on a dyn_net_on_drain leak (F34).
# test-term-raw-sigterm: forkpty + SIGTERM while keypress() holds raw mode over a Spawn child (F33 handler stacking).
# tsan-workers: builds .obj-tsan/dynajs from .obj/release/rules.mk + -fsanitize=thread (SKIP when the
# compiler cannot) and runs tests/core/tsan_worker_fetch.js, tsan_signal_handlers.js, tests/webrtc/tsan_worker_webrtc.js,
# test_file_async_rw.js and the dyna:ml *_async suites under it; TSAN_OPTIONS only sets halt_on_error=0 (every report class on).
# cronk-seeds / sqlk-seeds / kv_sst-seeds / kv_store-seeds / kv_wal-seeds / tty-seeds / termkeys-seeds / vtparse-seeds / lineedit-seeds / prompt-seeds / termfmt-seeds / ansi-seeds / args-seeds / persist-seeds / pty-seeds / docdb-seeds / bceval-seeds / jsmalloc-seeds / svc-seeds / mail-seeds / imap-seeds / pop3-seeds / ftpk-seeds / scram-seeds / wg_conf-seeds / wg_ip-seeds / wg_tun-seeds / ssh_wire-seeds / wireguard-seeds /
# wg_tcp-seeds / sftp_codec-seeds / fsops_glob-seeds / ds-flat-seeds / veck-persist-seeds / sketchk_lsh-seeds / unicode-width-seeds / markdown-seeds / webauthn-seeds / ctap-seeds / fstk-seeds: regenerate the fuzz seed corpora (tests/test-data.tsv run: rows).
# Skips (tools/run-suite.sh --skips convention): a target whose log has a skip line holding ALL-SKIP is SKIP (never cached,
# never a pass); other skip lines keep PASS and are counted (ledger column 6, "skipped-parts=N", also on CACHE lines).
# A passed log with a line starting SKIP is stored as PART (never cached). The last line "TOTAL ..." sums them. CTEST_LOGDIR=DIR relocates logs and ledger (runner selftest).
# so: builds tests/bjson.so and tests/park_sweep.so, the native-module fixtures test_bjson.js and
# test_shutdown_repark.js load. Output: one PASS/FAIL/SKIP line per target with its wall time; logs in
# .obj/ctest[-san]/NAME.log; exit 1 when any target is not PASS/SKIP. P=jobs (default 4).
# Engine sweeps (*isweep, *oomsweep) run through sweep-shards.sh: besides the target row, each finished case is ledgered in
# LOGDIR/cases/, so a killed or failed sweep resumes at the cases without a PASS on the same inputs (CTEST_FRESH reruns all).
# --key [--san] NAME...: print "NAME<TAB>key" as one() computes it (ledger re-stamps must use this, never a hand-built key).
# CTEST_KEY_V2: unset = on (per-target keys decide); empty = the whole-tree key; shadow = tree key decides, per-target recorded.
# CTEST_KEY_V2=shadow|on (ctest-key.sh, per-target keys from recorded inputs): shadow records PASSing targets under
# LOGDIR/deps and logs keyv2.tsv (target verdict key2 secs time skipped key1 would-skip) while key1 still decides; on skips by
# key2. With it set, --key adds a column: shadow = NAME key1 key2, on = NAME key2 key1 (column 2 always decides).
set -u
cd "$(dirname "$0")/../.."
export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1${UBSAN_OPTIONS:+:$UBSAN_OPTIONS}"
# LeakSanitizer is off by default under ASan on darwin and fatal ("not supported") in Apple clang's runtime: probe once, then
# detect_leaks=1 for every ASan target (ours last, so it wins over a caller's ASAN_OPTIONS).
mkdir -p .obj/ctest
_lsan_probe=.obj/ctest/lsan-probe.$$
if printf 'int main(void){return 0;}\n' | $(command -v clang >/dev/null 2>&1 && echo clang || echo gcc) -fsanitize=address -x c -o "$_lsan_probe" - 2>/dev/null \
    && ASAN_OPTIONS=detect_leaks=1 "$_lsan_probe" 2>&1 | grep -q "detect_leaks is not supported"; then
  echo "ctest: WARN this compiler's ASan runtime has no LeakSanitizer: leak checks are off for this run" >&2
else
  export ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}detect_leaks=1"
fi
rm -f "$_lsan_probe"; rm -rf "$_lsan_probe.dSYM"
ROOT=$PWD
SRC_DIR=src
NCPU=$( (command -v nproc >/dev/null 2>&1 && nproc) || sysctl -n hw.ncpu 2>/dev/null || echo 4 )
DEV_BUILD_J=${DEV_BUILD_J:-$NCPU}
CTEST_RUN_ID=${CTEST_RUN_ID:-$$}
export CTEST_RUN_ID DEV_BUILD_J
TARGETS="
test-offload-backlog-api
test-io-atomic
test-rtc-core
test-rtc-media
test-rtc-sdp
test-webrtc-dtls-openssl
test-webrtc-srtp
test-exec-close-fds
test-http-static-open
test-http-scan-diff
test-io-slurp-cap
test-regexp-prefilter
test-dtoa-subnormal
test-simd-bitmap
test-simd-diff
test-simd-f64
test-simd-int
test-simd-reductions
test-simd-sparse
test-text-kernels
test-utf16-kernels
test-simd-tiers
test-simd-x86
test-simd-i8
test-tensork-core
test-tensork-ops
test-tensork-st
test-tensork-bert
test-tensork-conv-rnn
test-tensork-vision-ctc
test-tensork-rope
test-tensork-x86
test-nn-isweep
test-orchain-isweep
test-initfail-isweep
test-vec-isweep
test-dyn-common
test-socket-cloexec
test-evloop-cloexec
test-evloop-batch
test-evloop-interest-flip
test-ui-core
test-decnum-core
test-idna-core
test-ctype-core
test-fsops-core
test-fmtcheck-core
test-mlk-core
test-mlk-cluster
test-veck-kmeans
test-veck-pq
test-mmapds-core
test-veck-ivf
test-veck-persist
test-veck-rerank
test-veck-muvera
test-simdk-tmac
test-cfgscan-core
test-graphk-core
test-textk-core
test-textk-oracle
test-textk-norm
test-textk-wp
test-textk-wp-nonnull
test-urlrec-alloc-fault
test-textk-uni
test-textk-hf
test-textk-batch
test-textk-bpe
test-textk-pre
test-sketchk
test-sketchk-lsh
test-sketchk-x86
test-dfk-core
test-docdb-oom
test-timek-core
test-cryptok-core
test-arck-core
test-netipk-core
test-semverk-core
test-cronk-core
test-cronk-zones
test-sqlk-core
test-kv-sst
test-jobqk
test-kv-store
test-kv-wal
test-fstk-core
test-ftsk-core
test-unicode-width-core
test-unicode-fuzz
test-ansik-core
test-vtpk-core
test-lineedit-core
test-prompt-core
test-prompt-fuzz
test-cellgrid-core
test-layout-core
test-cellgrid-fuzz
test-layout-fuzz
test-termfmt-core
test-termfmt-fuzz
test-termmd-core
test-termmd-fuzz
test-markdown-fuzz
test-markdown-oom
test-imgcells-core
test-imgcells-fuzz
test-tkk-core
test-args-core
test-args-model
test-args-getopt
test-validk-core
test-logk-core
test-ulid-mono-core
test-exprk-core
test-statk-core
test-sigk-core
test-mathxk-assign
test-geok-core
test-lak-core
test-tsk-core
test-imgk-core
test-audiok-core
test-audiok-feat
test-audiok-desc
test-canvask-core
test-importmap-core
test-trfk-core
test-pdfk-core
test-csvx-core
test-textdiff-core
test-yamlscalar-core
test-xmlscan-core
test-s3-core
test-httpk-core
test-crawlkit-core
test-htmlkit-core
test-ds-core
test-ds-containers
test-ds-algos
test-ds-moved
test-ds-concurrent
test-ds-standalone
test-ds-batch-fuzz
test-ds-bits-fuzz
test-ds-flat-fuzz
test-ds-sketch-fuzz
test-ds-quant-fuzz
test-ds-strs-fuzz
test-ds-omap-fuzz
test-ds-radix
test-oracle-path
test-oracle-mathx
test-mathx-debye
test-oracle-dict
test-ac-caps
test-dyn-sat
test-persist-core
test-ds-btree-oom
test-ds-parr
test-par
test-pool
test-pool-stress
test-pool-policy
test-pool-fuzz
test-pool-spin
test-dns-codec
test-pgwire-core
test-redis-resp-codec
test-frame-core
test-postgres-scram
test-timer
test-bc-read-safety
test-bc-operands
test-bc-operands-switch
test-bc-census
test-bc-regexp
test-stack-limit
test-interrupt-api
test-native-interrupt-boundary
test-string-poll
test-array-poll
test-gc-dead-context
test-native-borrow
test-fiber-stack
test-presize-oom
test-presize-oom-switch
test-native-borrow-switch
test-fiber-stack-switch
test-newstringlen-utf8
test-native-interrupt-boundary-switch
test-class-strict-oom
test-class-unregistered
test-oom-web
test-global-load-rejects
test-setproto-oom
test-stream-interrupt-api
test-interrupt-sites-api
test-docdb-api
test-file-reader-errno-api
test-serialize-interrupt-api
test-offload-hop-interrupt-api
test-waker-race-api
test-wst-interrupt-api
test-stream-oomsweep
test-http-cookiejar-api
test-ossl-atexit-api
test-cli-qbc-trust
test-crypto-argon2-oom
test-crypto-offload-api
test-parser-optional-chain-atom
test-parser-param-binding
test-file-async-api
test-net-interrupt-api
test-smtp-net-api
test-imap-api
test-pop3-api
test-smpp-api
test-webauthn-api
test-fido-api
test-ftp-api
test-postgres-copy-api
test-postgres-scram-api
test-postgres-cancel-api
test-postgres-conninfo-api
test-tls-end-point
test-module-isweep
test-stream-isweep
test-async-isweep
test-cron-stop-interrupt-api
test-jobqueue-close-api
test-http-ws-oom-api
test-sqlite-oom-api
test-cron-isweep
test-mesh-isweep
test-sql-isweep
test-fts-isweep
test-jobqueue-isweep
test-kv-isweep
test-posix-isweep
test-term-isweep
test-term-grid-isweep
test-term-image-isweep
test-term-prompt-isweep
test-term-format-isweep
test-tkk-isweep
test-tty-isweep
test-args-isweep
test-docdb-isweep
test-nlp-isweep
test-email-isweep
test-vm-isweep
test-ffi-isweep
test-nlp-batch-isweep
test-nlp-sketch-isweep
test-unicode-isweep
test-exception-lost
test-oom-error-object
test-malloc-pool-model
test-exit-teardown
test-backtrace-oom
test-aio-sendfile-busy
test-aio-hold-flush-order
test-aio-hold-pool
test-aio-udp-mmsg
test-udp-batch
test-aio-cpu-offload
test-aio-connect-offload
test-dns-foreign-answers
test-aio-disk
test-uring-sendfile
test-uring-connect-offload
test-uring-tick
test-uring-held
test-uring-taskrun
test-uring-one-enter
test-inflate-stream
test-crc32c-hw
test-crc32c-race
test-crc32-hw
test-xalloc
test-snappend
test-crc32-race
test-sha256-hw
test-aio-tls
test-redis-final-sweep
test-postgres-final-sweep
test-dns-final-sweep
test-net-udp-grave
test-aio-echo
test-io-reactor
test-redis-fdchurn
test-postgres-fdchurn
test-net-udp-selfclose
test-net-teardown-churn
test-redis-teardown-churn
test-postgres-teardown-churn
test-dns-teardown-churn
test-net-eyeballs-churn
test-net-hooks-leak
test-term-raw-sigterm
tsan-workers
test-webrtc-media-e2e
test-ssh-sntrup-kat
test-wireguard-noise
test-wireguard-transport
test-wireguard-device
test-wireguard-glue
test-wireguard-ip
test-wireguard-tcp
test-wireguard-tun
test-wireguard-conf
test-pty-core
test-pty-isweep
test-mailk-core
test-mailk-sasl
test-mailk-client
test-mailk-server
test-smppk-core
test-smppk-sim
test-mysqlk-core
test-mqttk-core
test-natsk-core
test-otelk-core
test-grpck-core
test-arrowk-core
test-parquetk-core
test-smpp-eng
test-imapk
test-imap-set
test-ftpk
test-dkim-core
test-meshk-wire
test-meshk-noise
test-meshk-nopq
test-meshk-acl
test-meshk-coord
test-meshk-nat
test-meshk-wipe
test-meshk-oom
test-webauthn-core
test-ctapk-core
"
ENG_CTX_TARGETS="
test-offload-backlog-api
test-string-poll
test-array-poll
test-gc-dead-context
test-native-borrow
test-fiber-stack
test-presize-oom
test-newstringlen-utf8
test-aio-tls
test-redis-final-sweep
test-postgres-final-sweep
test-dns-final-sweep
test-net-udp-grave
test-aio-echo
test-io-reactor
test-webrtc-media-e2e
test-global-load-rejects
test-setproto-oom
test-stream-interrupt-api
test-interrupt-sites-api
test-docdb-api
test-file-reader-errno-api
test-serialize-interrupt-api
test-offload-hop-interrupt-api
test-waker-race-api
test-wst-interrupt-api
test-oom-web
test-http-cookiejar-api
test-ossl-atexit-api
test-cli-qbc-trust
test-crypto-argon2-oom
test-crypto-offload-api
test-parser-optional-chain-atom
test-parser-param-binding
test-file-async-api
test-net-interrupt-api
test-smtp-net-api
test-imap-api
test-pop3-api
test-smpp-api
test-webauthn-api
test-fido-api
test-ftp-api
test-postgres-copy-api
test-postgres-scram-api
test-postgres-cancel-api
test-postgres-conninfo-api
test-tls-end-point
test-module-isweep
test-stream-isweep
test-stream-oomsweep
test-async-isweep
test-cron-stop-interrupt-api
test-jobqueue-close-api
test-http-ws-oom-api
test-sqlite-oom-api
test-cron-isweep
test-mesh-isweep
test-sql-isweep
test-fts-isweep
test-jobqueue-isweep
test-kv-isweep
test-posix-isweep
test-term-isweep
test-term-grid-isweep
test-term-image-isweep
test-term-prompt-isweep
test-term-format-isweep
test-tkk-isweep
test-tty-isweep
test-args-isweep
test-pty-isweep
test-docdb-isweep
test-nn-isweep
test-orchain-isweep
test-initfail-isweep
test-vec-isweep
test-nlp-isweep
test-email-isweep
test-vm-isweep
test-ffi-isweep
test-nlp-batch-isweep
test-nlp-sketch-isweep
test-unicode-isweep
"
export ENG_CTX_TARGETS
on_list(){ local x; for x in $2; do [ "$x" = "$1" ] && return 0; done; return 1; }
SAN_TARGETS="
test-offload-backlog-api
test-waker-race-api
test-global-load-rejects
test-setproto-oom
test-wst-interrupt-api
test-oom-web
test-serialize-interrupt-api
test-string-poll
test-array-poll
test-gc-dead-context
test-native-borrow
test-fiber-stack
test-presize-oom
test-newstringlen-utf8
test-aio-tls
test-http-cookiejar-api
test-ossl-atexit-api
test-cli-qbc-trust
test-crypto-argon2-oom
test-crypto-offload-api
test-parser-optional-chain-atom
test-parser-param-binding
test-file-async-api
test-net-interrupt-api
test-smtp-net-api
test-imap-api
test-pop3-api
test-smpp-api
test-webauthn-api
test-fido-api
test-ftp-api
test-postgres-copy-api
test-postgres-scram-api
test-postgres-cancel-api
test-postgres-conninfo-api
test-tls-end-point
test-redis-final-sweep
test-postgres-final-sweep
test-dns-final-sweep
test-net-udp-grave
test-aio-echo
test-io-reactor
test-redis-fdchurn
test-postgres-fdchurn
test-net-udp-selfclose
test-net-teardown-churn
test-redis-teardown-churn
test-postgres-teardown-churn
test-dns-teardown-churn
test-net-eyeballs-churn
test-webrtc-media-e2e
"
ENG_OBJ=.obj/release ENG_BUILD=release DYNAJS=./dynajs LOGDIR=.obj/ctest
KEY_ONLY=""
[ "${1:-}" = --key ] && { shift; KEY_ONLY=1; }
if [ "${1:-}" = --san ]; then
  shift; ENG_OBJ=.obj-san ENG_BUILD=san DYNAJS=./.obj-san/dynajs LOGDIR=.obj/ctest-san
  export LSAN_OPTIONS="suppressions=$PWD/tests/asan_suppressions.txt${LSAN_OPTIONS:+:$LSAN_OPTIONS}"
fi
[ "${1:-}" = --key ] && { shift; KEY_ONLY=1; }
LOGDIR=${CTEST_LOGDIR:-$LOGDIR}
export ENG_OBJ ENG_BUILD DYNAJS LOGDIR
eng_ctx(){
  [ -f "$ENG_OBJ/flags.env" ] && [ -f "$ENG_OBJ/objs.list" ] || { echo "FAIL: $1 links the objects in $ENG_OBJ: run ./build.sh $ENG_BUILD first"; return 1; }
  . "$ENG_OBJ/flags.env"
  ENG_LIBA=$ROOT/libdynajs.a; [ "$ENG_OBJ" = .obj/release ] || ENG_LIBA=$(cat "$ENG_OBJ/objs.list")
  ENG_CC=$CC ENG_CFLAGS=$CF ENG_LDFLAGS=$LDF ENG_LIBS=$LIBS ENG_LDEXPORT="" OBJDIR=$ENG_OBJ/src ENG_NAT_OBJS=""
  ENG_LIB_OBJS=$(tr ' ' '\n' < "$ENG_OBJ/objs.list" | sed -n "s|^$ENG_OBJ/src/\(.*\)\.o\$|\1|p" | tr '\n' ' ')
  make -q -f "$ENG_OBJ/rules.mk" $(tr ' ' '\n' < "$ENG_OBJ/objs.list" | grep '\.o$') >/dev/null 2>&1 || { echo "FAIL: $1: objects in $ENG_OBJ are older than their sources: run ./build.sh $ENG_BUILD first"; return 1; }
}
die(){ echo "FAIL: $*" >&2; exit 1; }
have(){ command -v "$1" >/dev/null 2>&1; }
_dir_objs(){
  local d="$1" f b
  [ -d "$SRC_DIR/$d" ] || return 0
  for f in "$SRC_DIR/$d"/*.c; do
    [ -f "$f" ] || continue
    b=${f##*/}
    case "$b" in *.inc.c) continue ;; esac
    printf '%s ' "$d/${b%.c}"
  done
}
core_objs(){
  [ -f "$SRC_DIR/core/dyn-$1.c" ] && printf '%s ' "dyn-$1"
  _dir_objs "core/$1"
}
core_lib_srcs(){
  local o
  for o in $(core_objs "$1"); do
    case "$o" in */*) printf '%s ' "$SRC_DIR/$o.c" ;; *) printf '%s ' "$SRC_DIR/core/$o.c" ;; esac
  done
}
ENG_CORE_LIBS="hash codec prng compress ds serial persist path mathx ac dict pool par timer dns resp scram snappy httpk unicode-width"
all_core_srcs(){ local n; for n in $ENG_CORE_LIBS; do core_lib_srcs "$n"; done; }
core_unity(){
  local f
  mkdir -p .obj
  for f in $(core_lib_srcs "$1"); do printf '#include "%s"\n' "$PWD/$f"; done > ".obj/$1-unity.c.$$.tmp" || return 1
  mv ".obj/$1-unity.c.$$.tmp" ".obj/$1-unity.c"
}
core_c17_each(){
  local lib="$1" f; shift
  for f in $(core_lib_srcs "$lib"); do
    "$@" -c "$f" -o ".obj/c17-$(basename "$f" .c).o" || { echo "FAIL: $f does not build alone as C17"; return 1; }
  done
}
engine_core_objs(){ printf '%s ' dynajs engine-parser engine-serialize; _dir_objs builtins; }
engine_core_srcs(){ local o; for o in $(engine_core_objs); do printf '%s ' "$SRC_DIR/$o.c"; done; }
reg_cc(){ have clang && { printf 'clang -ffp-contract=off'; return; }; printf 'gcc -ffp-contract=off'; }
_seed_hex(){ local o="" h=$3 i; for ((i = 0; i < ${#h}; i += 2)); do o="$o\\x${h:i:2}"; done; printf "$o" > "$1/$2"; }
_ossl_args(){
  local pc; pc=$( (command -v brew >/dev/null && brew --prefix --installed openssl@3.5 2>/dev/null) || true)
  [ -n "$pc" ] && pc="$pc/lib/pkgconfig"
  PKG_CONFIG_PATH="$pc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs openssl 2>/dev/null
}
_sqlite_args(){
  local pc; pc=$( (command -v brew >/dev/null && brew --prefix --installed sqlite 2>/dev/null) || true)
  [ -n "$pc" ] && pc="$pc/lib/pkgconfig"
  PKG_CONFIG_PATH="$pc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs sqlite3 2>/dev/null
}
_meshk_unit(){
  local ssl; ssl=$(_ossl_args) || { echo "SKIP: $(basename "$1" .c) needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
  # shellcheck disable=SC2086
  _clib_unit "meshk dns" "$@" src/core/dyn-wgcrypto.c src/core/dyn-pqk.c $ssl -lpthread
}
_clib_unit(){
  local libs="$1" t="$2" l srcs="" name
  shift 2
  name=${CLIB_NAME:-$(basename "$t" .c)}
  mkdir -p .obj
  for l in $libs; do
    core_c17_each "$l" $(reg_cc) -std=c17 -pedantic -Wall -Wextra -Werror -Wcast-qual -Wshadow -Wpointer-arith -Wvla -Wformat=2 \
      -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wswitch-enum -Wdouble-promotion -Wwrite-strings -Wundef \
      -funsigned-char -Isrc/core -Isrc ${CLIB_CFLAGS:-} || return 1
    srcs="$srcs $(core_lib_srcs "$l")"
  done
  # shellcheck disable=SC2086
  $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) \
    -std=c17 -pedantic -funsigned-char -Wall -Wextra -Isrc/core -Isrc "$t" $srcs "$@" -lm -o ".obj/$name" || return 1
  "./.obj/$name"
}
_fault_unit(){
  local libs="$1" t="$2" l srcs="" name lib
  shift 2
  name=$(basename "$t" .c)
  lib=$(sh tools/fault-interpose.sh) || { echo "SKIP ALL-SKIP: $name needs tools/fault-interpose.sh (a C compiler)"; return 0; }
  mkdir -p .obj
  for l in $libs; do srcs="$srcs $(core_lib_srcs "$l")"; done
  # shellcheck disable=SC2086
  $(reg_cc) -g -O1 -std=gnu17 -funsigned-char -Wall -Wextra -Isrc/core -Isrc "$t" $srcs "$@" -lm -o ".obj/$name" || return 1
  if [ "$(uname)" = Darwin ]; then DYLD_INSERT_LIBRARIES="$lib" "./.obj/$name"; else LD_PRELOAD="$lib" "./.obj/$name"; fi
}
ds_san_flags(){
  local f="-fno-sanitize-recover=all"
  echo 'int x;' | $(reg_cc) -fstrict-flex-arrays=2 -x c -c -o /dev/null - 2>/dev/null && f="$f -fstrict-flex-arrays=2"
  printf '%s' "$f"
}
_ctest_src(){ local c; for c in tests/*/"$1".c; do [ -f "$c" ] && { printf '%s' "$c"; return; }; done; printf 'tests/%s.c' "$1"; }
_require_dynajs(){
  [ -x "$DYNAJS" ] || die "${cmd:-run}: no $DYNAJS. Build one first: ./build.sh $ENG_BUILD"
}
_require_native_bin(){
  _require_dynajs
  "$DYNAJS" -e 'import("dyna:mathx")' >/dev/null 2>&1 || {
    echo "FAIL: $DYNAJS cannot load dyna:* modules."
    echo "      Build one first: ./build.sh $ENG_BUILD"
    exit 1
  }
}
_docker_uring(){  # $1 = name, $2 = test source, $3 = out name, $4.. extra defines
  local name="$1" src="$2" out="$3"; shift 3
  if ! docker info >/dev/null 2>&1; then
    echo "SKIP (not run here): $name needs docker (Linux-only io_uring backend) ALL-SKIP"
    return 0
  fi
  docker run --rm --security-opt seccomp=unconfined --security-opt label=disable --ulimit memlock=-1:-1 -v "$ROOT:/src" -w /src dynajs:deps bash -c "
    cc -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
     -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -DCONFIG_IO_URING $* \
     -Isrc -Isrc/core $src src/dyna-aio-uring.c \
     src/dyna-evloop.c src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c \
     -lpthread -luring -o /tmp/$out \
     && /tmp/$out"
}
_par_cc(){
  local dir="$1" j="$2" s o rc=0
  shift 2
  local srcs=()
  while [ $# -gt 0 ] && [ "$1" != -- ]; do srcs+=("$1"); shift; done
  [ $# -gt 0 ] && shift
  mkdir -p "$dir"
  PAR_CC_OBJS=""
  for s in "${srcs[@]}"; do
    o="$dir/$(printf '%s' "${s%.c}" | tr '/' '_').o"
    PAR_CC_OBJS="$PAR_CC_OBJS $o"
    rm -f "$o.fail"
    while [ "$(jobs -rp | wc -l | tr -d ' ')" -ge "$j" ]; do wait -n 2>/dev/null || sleep 0.05; done
    { $(reg_cc) "$@" -c "$s" -o "$o" || : > "$o.fail"; } &
  done
  wait
  for s in "${srcs[@]}"; do
    o="$dir/$(printf '%s' "${s%.c}" | tr '/' '_').o"
    [ -f "$o.fail" ] && { echo "FAIL: compile $s"; rc=1; }
  done
  return "$rc"
}
_ctest_shared_objs(){
  local name="$1" dir=".obj/ctest-$1" key="${CTEST_RUN_ID:-solo-$$}" w=0 holder
  shift
  [ -z "${CTK_COV:-}" ] || dir=$dir-cov
  mkdir -p "$dir"
  until mkdir "$dir/.lock" 2>/dev/null; do
    holder=$(cat "$dir/.lock/pid" 2>/dev/null)
    if [ -n "$holder" ] && ! kill -0 "$holder" 2>/dev/null; then rm -rf "$dir/.lock"; continue; fi
    sleep 0.2; w=$((w + 1))
    [ "$w" -lt 6000 ] || { echo "FAIL: ctest objects $name: lock held for 20 min ($dir/.lock)"; return 1; }
  done
  echo "$$" > "$dir/.lock/pid"
  if [ ! -f "$dir/.done.$key" ]; then
    rm -f "$dir"/.done.*
    _par_cc "$dir" "${DEV_BUILD_J:-$NCPU}" "$@" || { rm -rf "$dir/.lock"; return 1; }
    : > "$dir/.done.$key"
  else
    local a=()
    while [ $# -gt 0 ] && [ "$1" != -- ]; do a+=("$1"); shift; done
    PAR_CC_OBJS=""
    for a1 in "${a[@]}"; do PAR_CC_OBJS="$PAR_CC_OBJS $dir/$(printf '%s' "${a1%.c}" | tr '/' '_').o"; done
  fi
  rm -rf "$dir/.lock"
}
_tc_def(){
  local t=".obj/tcprobe-$$"
  mkdir -p "$t"
  if $(reg_cc) -O2 -Werror -o "$t/p" tools/tcprobe/caller.c tools/tcprobe/callee.c tools/tcprobe/ext.c 2>/dev/null && [ "$("$t/p")" = 48 ]; then printf %s -DCONFIG_TAILCALL_INTERP=1; fi
  rm -rf "$t"
}
_ctest_engine_san_objs(){
  # shellcheck disable=SC2046
  _ctest_shared_objs engine-san $(engine_core_srcs) src/dtoa.c src/cutils.c \
    src/libregexp.c src/libunicode.c src/dyna-io.c \
    src/core/simdk/simdk-core.c src/core/simdk/simdk-scalar.c src/core/simdk/simdk-neon.c \
    src/core/simdk/simdk-sse42.c src/core/simdk/simdk-avx2.c src/core/simdk/simdk-avx512.c \
    src/core/simdk/simdk-sve.c src/core/simdk/simdk-i8.c src/core/simdk/simdk-ai.c $(all_core_srcs) -- \
    -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
    -std=gnu17 -D_GNU_SOURCE '-DCONFIG_VERSION="x"' $(_tc_def) -I. -Isrc -Isrc/core
}
_ctest_engine_san_switch_objs(){
  # shellcheck disable=SC2046
  _ctest_shared_objs engine-san-switch $(engine_core_srcs) src/dtoa.c src/cutils.c \
    src/libregexp.c src/libunicode.c src/dyna-io.c \
    src/core/simdk/simdk-core.c src/core/simdk/simdk-scalar.c src/core/simdk/simdk-neon.c \
    src/core/simdk/simdk-sse42.c src/core/simdk/simdk-avx2.c src/core/simdk/simdk-avx512.c \
    src/core/simdk/simdk-sve.c src/core/simdk/simdk-i8.c src/core/simdk/simdk-ai.c $(all_core_srcs) -- \
    -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
    -std=gnu17 -D_GNU_SOURCE '-DCONFIG_VERSION="x"' -I. -Isrc -Isrc/core
}
_ctest_engine_rel_objs(){
  # shellcheck disable=SC2046
  _ctest_shared_objs engine-rel $(engine_core_srcs) src/dtoa.c src/cutils.c \
    src/libregexp.c src/libunicode.c src/dyna-io.c \
    src/core/simdk/simdk-core.c src/core/simdk/simdk-scalar.c src/core/simdk/simdk-neon.c \
    src/core/simdk/simdk-sse42.c src/core/simdk/simdk-avx2.c src/core/simdk/simdk-avx512.c \
    src/core/simdk/simdk-sve.c src/core/simdk/simdk-i8.c src/core/simdk/simdk-ai.c $(all_core_srcs) -- \
    -g -O1 -fno-omit-frame-pointer \
    -std=gnu17 -D_GNU_SOURCE '-DCONFIG_VERSION="x"' $(_tc_def) -I. -Isrc -Isrc/core
}
DOCDB_CORE_SRCS="$(echo src/core/docdb/*.c src/core/bson/*.c) src/core/mmapds/mds-sys.c src/core/mmapds/mds-store.c src/core/mmapds/mds-alloc.c src/core/mmapds/mds-val.c src/core/mmapds/mds-ehash.c src/core/ds/ds-roaring-bitmap.c src/core/ds/ds-alloc.c src/core/ds/ds-common.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c \
src/core/dyn-hash.c src/core/dyn-par.c src/core/dyn-pool.c src/core/dyn-prng.c src/libregexp.c src/libunicode.c src/cutils.c"
SIMD_SRCS="src/core/simdk/simdk-core.c src/core/simdk/simdk-scalar.c src/core/simdk/simdk-neon.c \
src/core/simdk/simdk-sse42.c src/core/simdk/simdk-avx2.c src/core/simdk/simdk-avx512.c src/core/simdk/simdk-sve.c src/core/simdk/simdk-i8.c src/core/simdk/simdk-ai.c"
_c_regression_targets(){
case "$1" in
  test-io-atomic)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc -DDYN_FSYNC_COUNT \
      tests/file/test_io_atomic_write.c src/dyna-io.c src/cutils.c -o .obj/test_io_atomic || return 1
    ./.obj/test_io_atomic ;;
  test-exec-close-fds)
    mkdir -p .obj
    _ecf_ran=0
    for _ecf_v in default:VARIANT_DEFAULT fail-close-range:VARIANT_FAIL_CLOSE_RANGE:DYN_CLOSE_TEST_FAIL_CLOSE_RANGE \
        getdents:VARIANT_GETDENTS:DYN_CLOSE_TEST_NO_CLOSE_RANGE \
        no-pidinfo:VARIANT_NO_PIDINFO:DYN_CLOSE_TEST_NO_PIDINFO \
        loop:VARIANT_LOOP:DYN_CLOSE_TEST_NO_CLOSE_RANGE:DYN_CLOSE_TEST_NO_GETDENTS:DYN_CLOSE_TEST_NO_PIDINFO:DYN_CLOSE_TEST_NO_CLOSEFROM; do
      _ecf_n=${_ecf_v%%:*}; _ecf_d=""
      for _ecf_x in $(echo "${_ecf_v#*:}" | tr ':' ' '); do _ecf_d="$_ecf_d -D$_ecf_x"; done
      $(reg_cc) -g -O1 -std=gnu17 -D_GNU_SOURCE -Isrc -DDYN_CLOSE_TEST_TRACE -DVARIANT="\"$_ecf_n\"" $_ecf_d \
        tests/core/test_exec_close_fds.c src/dyna-io.c src/cutils.c -lm -lpthread -o .obj/test_exec_close_fds_$_ecf_n || return 1
      ./.obj/test_exec_close_fds_$_ecf_n; _ecf_rc=$?
      [ $_ecf_rc -eq 77 ] && continue
      [ $_ecf_rc -eq 0 ] || return 1
      _ecf_ran=$((_ecf_ran + 1))
    done
    [ $_ecf_ran -ge 3 ] || { echo "test-exec-close-fds: only $_ecf_ran variants ran (want >= 3)"; return 1; } ;;
  test-http-static-open)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
      -Wall -Wextra -std=gnu17 -D_GNU_SOURCE -Isrc -Isrc/modules/http -DCONFIG_NATIVE_MODULES=1 -DCONFIG_NATIVE_MODULE_HTTP=1 \
      tests/http/test_http_static_open.c src/modules/http/http-static-open.c -o .obj/test_http_static_open || return 1
    ./.obj/test_http_static_open ;;
  test-http-scan-diff)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
      -Wall -Wextra -std=gnu17 -Isrc -Isrc/modules/http -DCONFIG_NATIVE_MODULES=1 -DCONFIG_NATIVE_MODULE_HTTP=1 \
      tests/http/test_http_scan_diff.c src/modules/http/http-scan.c src/core/httpk/httpk-field.c -o .obj/test_http_scan_diff || return 1
    ./.obj/test_http_scan_diff ;;
  test-io-slurp-cap)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc \
      tests/file/test_io_slurp_cap.c src/dyna-io.c src/cutils.c -o .obj/test_io_slurp_cap || return 1
    ./.obj/test_io_slurp_cap ;;
  test-regexp-prefilter)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Wno-unused-parameter -std=gnu17 -I. -Isrc \
      tests/core/test_regexp_prefilter.c src/libregexp.c src/cutils.c src/libunicode.c \
      $SIMD_SRCS -o .obj/test_regexp_prefilter || return 1
    ./.obj/test_regexp_prefilter ;;
  test-dtoa-subnormal)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Wno-unused-parameter -std=gnu17 -I. -Isrc \
      tests/core/test_dtoa_subnormal.c src/dtoa.c src/cutils.c -o .obj/test_dtoa_subnormal || return 1
    ./.obj/test_dtoa_subnormal ;;
  test-simd-bitmap)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Wno-unused-parameter -std=gnu17 -I. -Isrc \
      tests/simd/test_simd_bitmap.c $SIMD_SRCS src/cutils.c -o .obj/test_simd_bitmap || return 1
    ./.obj/test_simd_bitmap ;;
  # The SIMD/text kernel proofs had NO target at all (B1-08): the .c files sat
  # in tests/ with no build target naming them, so they ran in no gate and
  # under no manual subcommand. Self-contained: kernels + cutils only.
  test-simd-f64|test-simd-int|test-simd-reductions|test-simd-sparse|test-text-kernels|test-utf16-kernels|test-simd-tiers|test-simd-i8|test-simd-diff)
    mkdir -p .obj
    local kern="test_${1#test-}"; kern="${kern//-/_}"   # dashed name -> file stem
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Wno-unused-parameter -std=gnu17 -I. -Isrc \
      "$(_ctest_src "$kern")" $SIMD_SRCS src/cutils.c -lm -o ".obj/$1" || return 1
    ".obj/$1" ;;
  # The x86 tiers, EXECUTED on an Apple-silicon Mac. Code for an instruction
  # set this machine cannot run is unrun, not tested -- but Rosetta 2 runs
  # x86-64 here, advertising SSE4.2 by default and AVX2+FMA when
  # ROSETTA_ADVERTISE_AVX=1. So every kernel harness is built for x86_64 and
  # run twice, once per tier, under ASan+UBSan; each harness prints the tier
  # that actually ran and that line is checked, so a harness that silently
  # fell back to another tier fails instead of passing. Elsewhere (Linux, an
  # Intel Mac, no Rosetta) this is a LOUD skip: those hosts run their own tier
  # through the ordinary targets.
  test-simd-x86)
    if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ] || ! arch -x86_64 /usr/bin/true 2>/dev/null; then
      echo "test-simd-x86: SKIP -- needs Rosetta 2 on an Apple-silicon Mac (this host runs its own tier via test-simd-*) ALL-SKIP"
      return 0
    fi
    mkdir -p .obj/x86
    local h mode out rc want x86f="-arch x86_64 -w -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=gnu17 -I. -Isrc"
    # shellcheck disable=SC2086
    _par_cc .obj/x86/shared "${DEV_BUILD_J:-$NCPU}" $SIMD_SRCS src/cutils.c -- $x86f || { echo "FAIL: test-simd-x86: the SIMD sources do not build for x86_64"; return 1; }
    for h in test_simd_tiers test_simd_f64 test_simd_int test_simd_reductions test_text_kernels test_utf16_kernels test_simd_bitmap test_simd_i8 test_simd_diff; do
      # shellcheck disable=SC2086
      { clang $x86f "$(_ctest_src "$h")" $PAR_CC_OBJS -lm -o ".obj/x86/$h" || : > ".obj/x86/$h.fail"; } &
    done
    wait
    for h in test_simd_tiers test_simd_f64 test_simd_int test_simd_reductions test_text_kernels test_utf16_kernels test_simd_bitmap test_simd_i8 test_simd_diff; do
      [ -f ".obj/x86/$h.fail" ] && { rm -f ".obj/x86/$h.fail"; echo "FAIL: test-simd-x86: $h does not build for x86_64"; return 1; }
    done
    for h in test_simd_tiers test_simd_f64 test_simd_int test_simd_reductions test_text_kernels test_utf16_kernels test_simd_bitmap test_simd_i8 test_simd_diff; do
      for mode in sse4.2 avx2; do
        if [ "$mode" = avx2 ]; then
          out=$(ROSETTA_ADVERTISE_AVX=1 ".obj/x86/$h" 2>&1); rc=$?
          want='avx2=1|AVX2=1|tier: avx2'
        else
          out=$(".obj/x86/$h" 2>&1); rc=$?
          want='avx2=0|AVX2=0|tier: sse4.2'
        fi
        if [ "$rc" != 0 ]; then
          printf '%s\n' "$out" | tail -15
          echo "FAIL: test-simd-x86: $h on the $mode tier (rc=$rc)"; return 1
        fi
        printf '%s\n' "$out" | grep -E "$want" >/dev/null || {
          printf '%s\n' "$out" | head -3
          echo "FAIL: test-simd-x86: $h did not run on the $mode tier (its ISA line says otherwise)"; return 1; }
        echo "  $h [$mode]: ok"
      done
    done ;;
  # CLOEXEC / descriptor-inheritance proofs (B1-16: "exist, no build target").
  # dyna-aio.h and dyna-evloop.h only declare their types under
  # CONFIG_NATIVE_MODULES, so a target without that define cannot even compile.
  test-dyn-common)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
      -Wall -Wextra -Werror -std=gnu17 -D_GNU_SOURCE -Isrc/core \
      tests/core/test_dyn_common.c -o .obj/test_dyn_common || return 1
    ./.obj/test_dyn_common ;;
  test-socket-cloexec)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Wno-unused-parameter -std=gnu17 -D_GNU_SOURCE \
      -DCONFIG_NATIVE_MODULES -I. -Isrc -Isrc/core \
      tests/net/test_socket_cloexec.c src/dyna-aio.c src/dyna-evloop.c src/dyna-io.c \
      src/core/dyn-pool.c src/core/dyn-timer.c src/core/dyn-prng.c src/cutils.c \
      -lm -lpthread -o .obj/test_socket_cloexec || return 1
    ./.obj/test_socket_cloexec ;;
  test-evloop-cloexec)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Wno-unused-parameter -std=gnu17 -D_GNU_SOURCE \
      -DCONFIG_NATIVE_MODULES -I. -Isrc -Isrc/core \
      tests/core/test_evloop_cloexec.c src/dyna-evloop.c src/dyna-io.c \
      src/core/dyn-pool.c src/core/dyn-timer.c src/core/dyn-prng.c src/cutils.c \
      -lm -lpthread -o .obj/test_evloop_cloexec || return 1
    ./.obj/test_evloop_cloexec ;;
  test-evloop-batch)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Wno-unused-parameter -Wno-unused-result -std=gnu17 -D_GNU_SOURCE \
      -DCONFIG_NATIVE_MODULES -I. -Isrc -Isrc/core \
      tests/core/test_evloop_batch.c src/dyna-evloop.c src/dyna-io.c \
      src/core/dyn-pool.c src/core/dyn-timer.c src/core/dyn-prng.c src/cutils.c \
      -lm -lpthread -o .obj/test_evloop_batch || return 1
    ./.obj/test_evloop_batch ;;
  test-evloop-interest-flip)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Wno-unused-parameter -Wno-unused-result -std=gnu17 -D_GNU_SOURCE \
      -DCONFIG_NATIVE_MODULES -I. -Isrc -Isrc/core \
      tests/core/test_evloop_interest_flip.c src/dyna-evloop.c src/dyna-io.c \
      src/core/dyn-pool.c src/core/dyn-timer.c src/core/dyn-prng.c src/cutils.c \
      -lm -lpthread -o .obj/test_evloop_interest_flip || return 1
    ./.obj/test_evloop_interest_flip ;;
  test-ui-core)
    tools/fetch-ui-deps.sh --check || { echo "test-ui-core: third_party/ui is missing; run tools/fetch-ui-deps.sh"; return 1; }
    mkdir -p .obj
    $(reg_cc) -std=c17 -pedantic -Wall -Wextra -Werror -Wcast-qual -Wshadow -Wpointer-arith -Wvla -Wformat=2 \
      -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wswitch-enum -Wdouble-promotion -Wwrite-strings -Wundef \
      -isystem third_party/ui/stb -Isrc/core -c src/core/dyn-ui.c -o .obj/dyn-ui-c17.o || { echo "FAIL: dyn-ui.c does not build alone as C17"; return 1; }
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) \
      -Wall -Wextra -std=gnu17 -Isrc/core -isystem third_party/ui/stb -isystem third_party/ui/fonts \
      tests/ui/test_ui_core.c src/core/dyn-ui.c -lm -o .obj/test_ui_core || return 1
    ./.obj/test_ui_core ;;
  test-decnum-core)
    _clib_unit "decnum" tests/decimal/test_decnum_core.c ;;
  test-idna-core)
    _clib_unit "idna urlrec" tests/url/test_idna_core.c src/libunicode.c src/cutils.c ;;
  test-ctype-core)
    mkdir -p .obj
    $(reg_cc) -std=c17 -pedantic -Wall -Wextra -Werror -Wcast-qual -Wshadow -Wconversion -Wsign-conversion -Wundef \
      -Wstrict-prototypes -Wmissing-prototypes -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Isrc/core -include src/core/dyn-ctype.h tests/core/test_ctype_core.c -o .obj/test_ctype_core || return 1
    ./.obj/test_ctype_core ;;
  test-fsops-core)
    _clib_unit "fsops" tests/file/test_fsops_core.c -DDYN_FSYNC_COUNT ;;
  test-fmtcheck-core)
    _clib_unit "fmtcheck" tests/schema/test_fmtcheck_core.c ;;
  test-mlk-cluster)
    _clib_unit "mlk" tests/ml/test_mlk_cluster.c src/core/dyn-prng.c src/core/dyn-serial.c src/core/dyn-hash.c ;;
  test-veck-kmeans)
    mkdir -p .obj
    local vkw="-std=c17 -funsigned-char -Wall -Wextra -Werror -Wshadow -Wvla -Wformat=2 -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wdouble-promotion -Wundef -Wcast-qual -Wpointer-arith -Wswitch-enum -Wwrite-strings -Isrc/core -Isrc"
    local vks="src/core/dyn-prng.c src/core/dyn-par.c src/core/dyn-pool.c"
    # shellcheck disable=SC2086
    $(reg_cc) $vkw -pedantic -c src/core/vec/veck-kmeans.c -o .obj/c17-veck-kmeans.o || return 1
    # shellcheck disable=SC2086
    _clib_unit "" tests/vec/test_veck_kmeans.c $vks -lpthread || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer -std=c17 -funsigned-char -Isrc/core -Isrc tests/vec/test_veck_kmeans.c $vks -lm -lpthread -o .obj/test_veck_kmeans_tsan || return 1
    DYN_FUZZ_ONLY=threads ./.obj/test_veck_kmeans_tsan ;;
  test-veck-pq)
    mkdir -p .obj
    local vpw="-std=c17 -funsigned-char -Wall -Wextra -Werror -Wshadow -Wvla -Wformat=2 -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wdouble-promotion -Wundef -Wcast-qual -Wpointer-arith -Wswitch-enum -Wwrite-strings -Isrc/core -Isrc"
    local vps="src/core/dyn-prng.c src/core/dyn-par.c src/core/dyn-pool.c"
    # shellcheck disable=SC2086
    $(reg_cc) $vpw -pedantic -c src/core/vec/veck-pq.c -o .obj/c17-veck-pq.o || return 1
    # shellcheck disable=SC2086
    _clib_unit "" tests/vec/test_veck_pq.c $vps -lpthread || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer -std=c17 -funsigned-char -Isrc/core -Isrc tests/vec/test_veck_pq.c $vps -lm -lpthread -o .obj/test_veck_pq_tsan || return 1
    DYN_FUZZ_ONLY=threads ./.obj/test_veck_pq_tsan ;;
  test-mmapds-core)
    mkdir -p .obj
    local mdss="src/core/mmapds/mds-sys.c src/core/mmapds/mds-store.c src/core/mmapds/mds-alloc.c src/core/mmapds/mds-val.c src/core/mmapds/mds-ehash.c src/core/mmapds/mds-bptree.c"
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=c17 -D_GNU_SOURCE -Wall -Wextra -Werror -Wcast-qual -Wdouble-promotion -Isrc -Isrc/core/mmapds tests/mmapds/test_mmapds_core.c $mdss -lm -lpthread -o .obj/test_mmapds_core || return 1
    ./.obj/test_mmapds_core ;;
  test-veck-ivf)
    mkdir -p .obj
    local viw="-std=c17 -funsigned-char -Wall -Wextra -Werror -Wshadow -Wvla -Wformat=2 -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wdouble-promotion -Wundef -Wcast-qual -Wpointer-arith -Wswitch-enum -Wwrite-strings -Isrc/core -Isrc"
    # shellcheck disable=SC2086
    $(reg_cc) $viw -pedantic -c src/core/vec/veck-ivf.c -o .obj/c17-veck-ivf.o || return 1
    local vis="src/core/dyn-prng.c src/core/dyn-par.c src/core/dyn-pool.c src/core/ds/ds-bitset.c src/core/ds/ds-roaring-bitmap.c src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c"
    _clib_unit "" tests/vec/test_veck_ivf.c $vis -lpthread || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer -std=c17 -funsigned-char -Isrc/core -Isrc tests/vec/test_veck_ivf.c $vis -lm -lpthread -o .obj/test_veck_ivf_tsan || return 1
    DYN_FUZZ_ONLY=threads ./.obj/test_veck_ivf_tsan ;;
  test-veck-persist)
    mkdir -p .obj
    # shellcheck disable=SC2086
    $(reg_cc) -std=c17 -funsigned-char -Wall -Wextra -Werror -Wshadow -Wvla -Wformat=2 -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wdouble-promotion -Wundef -Wcast-qual -Wpointer-arith -Wswitch-enum -Wwrite-strings -Isrc/core -Isrc -pedantic -c src/core/vec/veck-persist.c -o .obj/c17-veck-persist.o || return 1
    # shellcheck disable=SC2086
    _clib_unit "" tests/vec/test_veck_persist.c src/core/dyn-prng.c src/core/dyn-par.c src/core/dyn-pool.c src/core/ds/ds-bitset.c src/core/ds/ds-roaring-bitmap.c src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c src/core/dyn-persist.c src/core/dyn-hash.c $SIMD_SRCS -lpthread ;;
  test-veck-rerank)
    _clib_unit "tensork simdk" tests/vec/test_veck_rerank.c src/core/vec/veck-rerank.c -lpthread ;;
  test-veck-muvera)
    _clib_unit "tensork simdk" tests/vec/test_veck_muvera.c src/core/vec/veck-muvera.c -lpthread ;;
  test-simdk-tmac)
    _clib_unit "simdk" tests/simd/test_simdk_tmac.c -lpthread ;;
  test-tensork-core)
    _clib_unit "tensork simdk" tests/nn/test_tensork_core.c -lpthread ;;
  test-tensork-ops)
    _clib_unit "tensork simdk" tests/nn/test_tensork_ops.c -lpthread ;;
  test-tensork-st)
    _clib_unit "tensork simdk" tests/nn/test_tensork_st.c -lpthread ;;
  test-tensork-bert)
    _clib_unit "tensork simdk" tests/nn/test_tensork_bert.c -lpthread ;;
  test-tensork-conv-rnn)
    _clib_unit "tensork simdk" tests/nn/test_tensork_conv_rnn.c -lpthread ;;
  test-tensork-vision-ctc)
    _clib_unit "tensork simdk" tests/nn/test_tensork_vision_ctc.c -lpthread ;;
  test-tensork-rope)
    _clib_unit "tensork simdk" tests/nn/test_tensork_rope.c -lpthread ;;
  test-tensork-x86)
    if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ] || ! arch -x86_64 /usr/bin/true 2>/dev/null; then
      echo "test-tensork-x86: SKIP -- needs Rosetta 2 on an Apple-silicon Mac (this host runs its own tier via test-tensork-core) ALL-SKIP"
      return 0
    fi
    mkdir -p .obj/x86
    local x86t="-arch x86_64 -w -ffp-contract=off -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -std=gnu17 -Isrc/core -Isrc" xo xrc
    # shellcheck disable=SC2086
    local xt
    for xt in test_tensork_core test_tensork_ops test_tensork_bert; do
      clang $x86t tests/nn/$xt.c $(core_lib_srcs tensork) $(core_lib_srcs simdk) -lm -lpthread -o .obj/x86/$xt || { echo "FAIL: test-tensork-x86: $xt does not build for x86_64"; return 1; }
      for xo in sse4.2 avx2; do
        if [ "$xo" = avx2 ]; then xrc=$(ROSETTA_ADVERTISE_AVX=1 .obj/x86/$xt 2>&1); else xrc=$(.obj/x86/$xt 2>&1); fi
        printf "%s\n" "$xrc" | tail -3
        printf "%s\n" "$xrc" | grep -q "all passed" || { echo "FAIL: test-tensork-x86 $xt on the $xo tier"; return 1; }
        printf "%s\n" "$xrc" | grep -q "tier: $([ "$xo" = avx2 ] && echo avx2 || echo scalar)" || { echo "FAIL: test-tensork-x86 $xt did not run on the $xo tier"; return 1; }
      done
    done ;;
  test-sketchk)
    mkdir -p .obj
    core_c17_each sketchk $(reg_cc) -std=c17 -pedantic -Wall -Wextra -Werror -Wcast-qual -Wshadow -Wpointer-arith -Wvla -Wformat=2 \
      -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wswitch-enum -Wdouble-promotion -Wwrite-strings -Wundef -funsigned-char -Isrc/core -Isrc || return 1
    _clib_unit "textk simdk unicode-width" tests/nlp/test_sketchk.c src/core/dyn-hash.c ;;
  test-sketchk-lsh)
    _clib_unit "ds" tests/nlp/test_sketchk_lsh.c src/core/dyn-hash.c src/core/sketchk/sketchk-lsh.c src/core/sketchk/sketchk-lsh-file.c src/core/dyn-persist.c -DDYN_LSH_MAX_ITEMS=2000u ;;
  test-sketchk-x86)
    if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ] || ! arch -x86_64 /usr/bin/true 2>/dev/null; then
      echo "test-sketchk-x86: SKIP -- needs Rosetta 2 on an Apple-silicon Mac (this host runs its own kernels via test-sketchk) ALL-SKIP"
      return 0
    fi
    mkdir -p .obj/x86
    local sko skm
    # shellcheck disable=SC2046
    clang -arch x86_64 -w -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -std=gnu17 -funsigned-char -Isrc/core -Isrc \
      tests/nlp/test_sketchk.c src/core/dyn-hash.c $(core_lib_srcs textk) $(core_lib_srcs simdk) $(core_lib_srcs unicode-width) -lm -o .obj/x86/test_sketchk || { echo "FAIL: test-sketchk does not build for x86_64"; return 1; }
    for skm in 0 1; do
      sko=$(ROSETTA_ADVERTISE_AVX=$skm .obj/x86/test_sketchk 2>&1)
      printf '%s\n' "$sko" | tail -4
      printf '%s\n' "$sko" | grep -q "all passed" || { echo "FAIL: test-sketchk-x86 (avx=$skm)"; return 1; }
      printf '%s\n' "$sko" | grep -qx "kernels: scalar v128$([ "$skm" = 1 ] && echo ' avx2')" || { echo "FAIL: test-sketchk-x86 (avx=$skm) ran other kernels"; return 1; }
    done ;;
  test-mlk-core)
    _clib_unit "mlk" tests/ml/test_mlk_core.c src/core/dyn-prng.c src/core/dyn-serial.c src/core/dyn-hash.c ;;
  test-cfgscan-core)
    _clib_unit "cfgscan" tests/config/test_cfgscan_core.c ;;
  test-textk-core)
    _clib_unit "textk simdk unicode-width" tests/nlp/test_textk_core.c ;;
  test-textk-oracle)
    mkdir -p .obj
    local tl
    for tl in $(core_lib_srcs textk); do
      $(reg_cc) -std=c17 -pedantic -Wall -Wextra -Werror -Wcast-qual -Wshadow -Wpointer-arith -Wvla -Wformat=2 -Wimplicit-fallthrough -Wstrict-prototypes \
        -Wmissing-prototypes -Wswitch-enum -Wdouble-promotion -Wwrite-strings -Wundef -funsigned-char -Isrc/core -Isrc -c "$tl" -o ".obj/c17-$(basename "$tl" .c).o" || return 1
    done
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -std=gnu17 -I. -Isrc -Isrc/core \
      tests/nlp/test_textk_oracle.c src/libregexp.c src/cutils.c src/libunicode.c $SIMD_SRCS $(core_lib_srcs textk) $(core_lib_srcs unicode-width) -lm -o .obj/test_textk_oracle || return 1
    ./.obj/test_textk_oracle ;;
  test-textk-norm)
    mkdir -p .obj
    local tn
    for tn in $(core_lib_srcs textk); do
      $(reg_cc) -std=c17 -pedantic -Wall -Wextra -Werror -Wcast-qual -Wshadow -Wpointer-arith -Wvla -Wformat=2 -Wimplicit-fallthrough -Wstrict-prototypes \
        -Wmissing-prototypes -Wswitch-enum -Wdouble-promotion -Wwrite-strings -Wundef -funsigned-char -Isrc/core -Isrc -c "$tn" -o ".obj/c17-$(basename "$tn" .c).o" || return 1
    done
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -std=gnu17 -I. -Isrc -Isrc/core \
      tests/nlp/test_textk_norm.c src/libunicode.c src/cutils.c $SIMD_SRCS $(core_lib_srcs textk) $(core_lib_srcs unicode-width) -lm -o .obj/test_textk_norm || return 1
    ./.obj/test_textk_norm ;;
  test-textk-wp)
    _clib_unit "textk simdk unicode-width" tests/nlp/test_textk_wp.c ;;
  test-textk-wp-nonnull)
    CLIB_NAME=test_textk_wp_nonnull _clib_unit "textk simdk unicode-width" tests/nlp/test_textk_wp.c -include tests/lib/dyn-nonnull-libc.h ;;
  test-urlrec-alloc-fault)
    _fault_unit "idna urlrec" tests/url/test_urlrec_alloc_fault.c src/libunicode.c src/cutils.c ;;
  test-textk-uni)
    _clib_unit "textk simdk unicode-width" tests/nlp/test_textk_uni.c ;;
  test-textk-hf)
    _clib_unit "textk simdk unicode-width" tests/nlp/test_textk_hf.c ;;
  test-textk-batch)
    _clib_unit "textk simdk unicode-width" tests/nlp/test_textk_batch.c ;;
  test-textk-bpe)
    _clib_unit "textk simdk unicode-width" tests/nlp/test_textk_bpe.c ;;
  test-textk-pre)
    _clib_unit "textk simdk unicode-width" tests/nlp/test_textk_pre.c ;;
  test-graphk-core)
    _clib_unit "graphk ds prng par pool" tests/structures/test_graphk_core.c && _clib_unit "graphk ds prng par pool" tests/structures/test_graphk_analytics.c ;;
  test-exprk-core)
    _clib_unit "exprk" tests/mathx/test_exprk_core.c ;;
  test-logk-core)
    _clib_unit "logk simdk" tests/log/test_logk_core.c ;;
  test-ulid-mono-core)
    _clib_unit "" tests/uuid/test_ulid_mono_core.c ;;
  test-validk-core)
    _clib_unit "validk" tests/validate/test_validk_core.c ;;
  test-kv-store)
    _clib_unit "kv hash pool" tests/kv/test_kv_store.c src/fuzz/fuzz_kv_store.c src/core/ds/ds-bloom-filter.c src/core/ds/ds-common.c \
      src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c -include tests/kv/kv_oom.h -lpthread ;;
  test-kv-sst)
    _clib_unit "kv hash pool" tests/kv/test_kv_sst.c src/fuzz/fuzz_kv_sst.c src/core/ds/ds-bloom-filter.c src/core/ds/ds-common.c \
      src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c -include tests/kv/kv_oom.h -lpthread ;;
  test-kv-wal)
    _clib_unit "kv hash pool" tests/kv/test_kv_wal.c src/fuzz/fuzz_kv_wal.c src/core/ds/ds-bloom-filter.c src/core/ds/ds-common.c \
      src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c -include tests/kv/kv_oom.h -lpthread ;;
  test-cronk-core)
    _clib_unit "cronk" tests/cron/test_cronk_core.c src/fuzz/fuzz_cronk.c -include tests/cron/cron_oom.h ;;
  test-cronk-zones)
    _clib_unit "cronk" tests/cron/test_cronk_zones.c ;;
  test-sqlk-core)
    _clib_unit "sqlk" tests/sql/test_sqlk_core.c src/fuzz/fuzz_sqlk.c ;;
  test-jobqk)
    _sqlite_args=$(_sqlite_args) || { echo "SKIP ALL-SKIP: test-jobqk needs SQLite via pkg-config"; exit 0; }
    # shellcheck disable=SC2086
    CLIB_CFLAGS="-DCONFIG_SQLITE ${_sqlite_args%% -L*}" _clib_unit "jobqk cronk" tests/jobqueue/test_jobqk.c src/fuzz/fuzz_jobqk.c -include tests/jobqueue/jobqk_oom.h -DCONFIG_SQLITE $_sqlite_args -lpthread ;;
  test-fstk-core)
    _clib_unit "fstk hash" tests/fts/test_fstk_core.c src/fuzz/fuzz_fstk.c -include tests/fts/fstk_oom.h ;;
  test-ftsk-core)
    CLIB_CFLAGS="-D_GNU_SOURCE" _clib_unit "ftsk fstk hash par pool" tests/fts/test_ftsk_core.c src/fuzz/fuzz_ftsk.c -include tests/fts/fstk_oom.h -D_GNU_SOURCE -lpthread ;;
  test-semverk-core)
    _clib_unit "semverk ctype" tests/semver/test_semverk_core.c ;;
  test-unicode-width-core)
    _clib_unit "unicode-width" tests/unicode/test_unicode_width_core.c ;;
  test-unicode-fuzz)
    _clib_unit "unicode-width" tests/unicode/test_unicode_fuzz.c src/fuzz/fuzz_unicode_width.c ;;
  test-args-core)
    _clib_unit "args unicode-width" tests/args/test_args_core.c ;;
  test-args-model)
    _clib_unit "args unicode-width" tests/args/test_args_model.c ;;
  test-args-getopt)
    _clib_unit "args unicode-width" tests/args/test_args_getopt.c ;;
  test-ansik-core)
    _clib_unit "ansi vtparse simdk" tests/term/test_ansik_core.c ;;
  test-cellgrid-core)
    _clib_unit "cellgrid ansi vtparse unicode-width simdk" tests/term/test_cellgrid_core.c ;;
  test-layout-core)
    _clib_unit "layout" tests/term/test_layout_core.c ;;
  test-cellgrid-fuzz)
    _clib_unit "cellgrid ansi vtparse unicode-width simdk" tests/term/test_cellgrid_fuzz.c src/fuzz/fuzz_cellgrid.c ;;
  test-layout-fuzz)
    _clib_unit "layout" tests/term/test_layout_fuzz.c src/fuzz/fuzz_layout.c ;;
  test-termfmt-core)
    _clib_unit "ansi unicode-width simdk" tests/term/test_termfmt_core.c ;;
  test-termfmt-fuzz|test-termmd-core|test-termmd-fuzz|test-markdown-fuzz|test-markdown-oom)
    mkdir -p ".obj/termmd-simd-$1"
    local to md_objs=""
    for to in $SIMD_SRCS src/cutils.c src/libunicode.c; do
      $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=gnu17 -I. -Isrc \
        -c "$to" -o ".obj/termmd-simd-$1/$(basename "$to" .c).o" || return 1
      md_objs="$md_objs .obj/termmd-simd-$1/$(basename "$to" .c).o"
    done
    case "$1" in
      test-termmd-core) # shellcheck disable=SC2086
        _clib_unit "ansi unicode-width" tests/term/test_termmd_core.c $md_objs ;;
      test-termmd-fuzz) # shellcheck disable=SC2086
        _clib_unit "ansi unicode-width termfmt markdown htmlkit" tests/term/test_termmd_fuzz.c src/fuzz/fuzz_termmd.c $md_objs ;;
      test-markdown-fuzz) # shellcheck disable=SC2086
        _clib_unit "markdown htmlkit" tests/html/test_markdown_fuzz.c src/fuzz/fuzz_markdown.c $md_objs ;;
      test-markdown-oom)
        local mo md_ren=""
        for mo in $(core_lib_srcs markdown) $(core_lib_srcs htmlkit); do
          $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -std=c17 -funsigned-char -Isrc/core -Isrc \
            -include stdlib.h -Dmalloc=t_malloc -Dcalloc=t_calloc -Drealloc=t_realloc -Dfree=t_free -c "$mo" -o ".obj/termmd-simd-$1/ren-$(basename "$mo" .c).o" || return 1
          md_ren="$md_ren .obj/termmd-simd-$1/ren-$(basename "$mo" .c).o"
        done
        # shellcheck disable=SC2086
        _clib_unit "" tests/html/test_markdown_oom.c $md_ren $md_objs ;;
      *) # shellcheck disable=SC2086
        _clib_unit "ansi unicode-width termfmt markdown htmlkit" tests/term/test_termfmt_fuzz.c src/fuzz/fuzz_termfmt.c $md_objs ;;
    esac ;;
  test-imgcells-core)
    local zl=""
    printf "#include <zlib.h>\nint main(void){return 0;}\n" | $(reg_cc) -x c - -lz -o .obj/zlib_probe 2>/dev/null && zl="-DIMK_ZLIB -lz"
    _clib_unit "image-cells ansi vtparse codec simdk compress hash par pool" tests/term/test_imgcells_core.c $zl ;;
  test-imgcells-fuzz)
    _clib_unit "image-cells ansi vtparse codec simdk compress hash par pool" tests/term/test_imgcells_fuzz.c src/fuzz/fuzz_imagecells.c ;;
  test-vtpk-core)
    _clib_unit "vtparse" tests/term/test_vtpk_core.c ;;
  test-lineedit-core)
    _clib_unit "lineedit unicode-width" tests/term/test_lineedit_core.c ;;
  test-prompt-core)
    _clib_unit "prompt unicode-width" tests/term/test_prompt_core.c ;;
  test-prompt-fuzz)
    _clib_unit "prompt unicode-width" tests/term/test_prompt_fuzz.c src/fuzz/fuzz_prompt.c ;;
  test-tkk-core)
    _clib_unit "termkeys vtparse" tests/term/test_tkk_core.c ;;
  test-rtc-core)
    _clib_unit "rtc hash" tests/webrtc/test_rtc_core.c ;;
  test-frame-core)
    _clib_unit "frame" tests/net/test_frame_decoder.c ;;
  test-rtc-media)
    _clib_unit "rtc hash" tests/webrtc/test_rtc_media.c ;;
  test-rtc-sdp)
    _clib_unit "rtc hash" tests/webrtc/test_rtc_sdp.c ;;
  test-webrtc-dtls-openssl)
    local osslpc
    osslpc=$( (command -v brew >/dev/null && brew --prefix --installed openssl@3.5 2>/dev/null) || true)
    [ -n "$osslpc" ] && osslpc="$osslpc/lib/pkgconfig"
    PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --exists openssl || { echo "SKIP: test-webrtc-dtls-openssl needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
    mkdir -p .obj/webrtc-dtls-openssl
    # shellcheck disable=SC2046
    _clib_unit "rtc hash" tests/webrtc/test_webrtc_dtls_openssl.c src/modules/webrtc/webrtc-dtls.c src/modules/webrtc/webrtc-srtp.c -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -DCONFIG_NATIVE_MODULE_WEBRTC -DCONFIG_TLS \
      $(PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs openssl) ;;
  test-wireguard-noise)
    local osslpc
    osslpc=$( (command -v brew >/dev/null && brew --prefix --installed openssl@3.5 2>/dev/null) || true)
    [ -n "$osslpc" ] && osslpc="$osslpc/lib/pkgconfig"
    PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --exists openssl || { echo "SKIP: test-wireguard-noise needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
    # shellcheck disable=SC2046
    _clib_unit "" tests/wireguard/test_wg_noise.c src/core/dyn-wgcrypto.c src/modules/wireguard/wg-noise.c -DCONFIG_NATIVE_MODULES -DCONFIG_NATIVE_MODULE_WIREGUARD -Dcalloc=wg_t_calloc \
      $(PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs openssl) -lpthread ;;
  test-wireguard-ip)
    _clib_unit "" tests/wireguard/test_wg_ip.c src/modules/wireguard/wg-ip.c src/fuzz/fuzz_wg_ip.c -D_GNU_SOURCE ;;
  test-wireguard-tcp)
    _clib_unit "" tests/wireguard/test_wg_tcp.c src/modules/wireguard/wg-tcp.c src/modules/wireguard/wg-tcp-sack.c src/modules/wireguard/wg-tcp-timer.c src/modules/wireguard/wg-tcp-input.c src/modules/wireguard/wg-ip.c src/fuzz/fuzz_wg_tcp.c -D_GNU_SOURCE -Dmalloc=t_malloc ;;
  test-wireguard-tun)
    _clib_unit "" tests/wireguard/test_wg_tun.c src/modules/wireguard/wg-tun.c src/fuzz/fuzz_wg_tun.c -D_GNU_SOURCE ;;
  test-pty-core)
    _clib_unit "pty" tests/pty/test_pty_core.c src/core/dyn-childreg.c src/fuzz/fuzz_pty.c -D_GNU_SOURCE -include tests/pty/pty_failalloc.h ;;
  test-wireguard-conf)
    _clib_unit "" tests/wireguard/test_wg_conf.c src/modules/wireguard/wg-conf.c src/fuzz/fuzz_wg_conf.c -D_GNU_SOURCE ;;
  test-wireguard-device)
    local osslpc
    osslpc=$( (command -v brew >/dev/null && brew --prefix --installed openssl@3.5 2>/dev/null) || true)
    [ -n "$osslpc" ] && osslpc="$osslpc/lib/pkgconfig"
    PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --exists openssl || { echo "SKIP: test-wireguard-device needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
    mkdir -p .obj
    # shellcheck disable=SC2046
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -D_GNU_SOURCE -c -Ddyn_aio_offload_cpu=wg_test_offload_cpu -Dwg_rl_new=wg_test_rl_new \
      -DCONFIG_NATIVE_MODULES -DCONFIG_NATIVE_MODULE_WIREGUARD -Isrc -Isrc/core $(PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --cflags openssl) \
      src/modules/wireguard/wg-device.c -o .obj/wg_device_inj.o || return 1
    mkdir -p .obj
    # shellcheck disable=SC2046
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -D_GNU_SOURCE \
      -DCONFIG_NATIVE_MODULES -DCONFIG_NATIVE_MODULE_WIREGUARD -Isrc -Isrc/core tests/wireguard/test_wg_device.c \
      src/core/dyn-wgcrypto.c src/modules/wireguard/wg-noise.c src/modules/wireguard/wg-transport.c src/modules/wireguard/wg-timers.c \
      src/modules/wireguard/wg-table.c .obj/wg_device_inj.o src/modules/wireguard/wg-ip.c src/dyna-aio.c src/dyna-evloop.c src/dyna-io.c src/core/dyn-pool.c \
      src/core/dyn-timer.c src/cutils.c $(PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs openssl) -lm -lpthread \
      -o .obj/test_wg_device || return 1
    ./.obj/test_wg_device ;;
  test-wireguard-glue)
    local osslpc
    osslpc=$( (command -v brew >/dev/null && brew --prefix --installed openssl@3.5 2>/dev/null) || true)
    [ -n "$osslpc" ] && osslpc="$osslpc/lib/pkgconfig"
    PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --exists openssl || { echo "SKIP: test-wireguard-glue needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
    mkdir -p .obj
    # shellcheck disable=SC2046
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -D_GNU_SOURCE \
      -DCONFIG_NATIVE_MODULES -DCONFIG_NATIVE_MODULE_WIREGUARD -Isrc -Isrc/core tests/wireguard/test_wg_glue.c src/modules/wireguard/wg-glue.c \
      src/core/dyn-wgcrypto.c src/modules/wireguard/wg-noise.c src/modules/wireguard/wg-transport.c src/modules/wireguard/wg-timers.c \
      src/modules/wireguard/wg-table.c src/modules/wireguard/wg-device.c src/modules/wireguard/wg-ip.c src/modules/wireguard/wg-tun.c \
      src/modules/wireguard/wg-tcp.c src/modules/wireguard/wg-tcp-sack.c src/modules/wireguard/wg-tcp-timer.c src/modules/wireguard/wg-tcp-input.c \
      src/dyna-aio.c src/dyna-evloop.c src/dyna-io.c src/core/dyn-pool.c \
      src/core/dyn-timer.c src/cutils.c $(PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs openssl) -lm -lpthread \
      -o .obj/test_wg_glue || return 1
    ./.obj/test_wg_glue ;;
  test-wireguard-transport)
    local osslpc
    osslpc=$( (command -v brew >/dev/null && brew --prefix --installed openssl@3.5 2>/dev/null) || true)
    [ -n "$osslpc" ] && osslpc="$osslpc/lib/pkgconfig"
    PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --exists openssl || { echo "SKIP: test-wireguard-transport needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
    # shellcheck disable=SC2046
    _clib_unit "" tests/wireguard/test_wg_transport.c src/core/dyn-wgcrypto.c src/modules/wireguard/wg-noise.c src/modules/wireguard/wg-transport.c \
      src/modules/wireguard/wg-timers.c src/modules/wireguard/wg-table.c src/fuzz/fuzz_wireguard.c src/core/dyn-pool.c -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -DCONFIG_NATIVE_MODULE_WIREGUARD \
      $(PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs openssl) -lpthread ;;
  test-ssh-sntrup-kat)
    local osslpc
    osslpc=$( (command -v brew >/dev/null && brew --prefix --installed openssl@3.5 2>/dev/null) || true)
    [ -n "$osslpc" ] && osslpc="$osslpc/lib/pkgconfig"
    PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --exists openssl || { echo "SKIP: test-ssh-sntrup-kat needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
    # shellcheck disable=SC2046
    _clib_unit "" tests/ssh/test_sntrup_kat.c src/modules/ssh/ssh-sntrup.c -Isrc/modules/ssh -DCONFIG_NATIVE_MODULES -DCONFIG_NATIVE_MODULE_SSH \
      $(PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs openssl) ;;
  test-smppk-core)
    _clib_unit "smppk" tests/smpp/test_smppk_core.c ;;
  test-mysqlk-core)
    _clib_unit "mysqlk hash" tests/mysql/test_mysqlk_core.c ;;
  test-mqttk-core)
    _clib_unit "mqttk" tests/mqtt/test_mqttk_core.c ;;
  test-natsk-core)
    _clib_unit "natsk" tests/nats/test_natsk_core.c ;;
  test-otelk-core)
    _clib_unit "otelk" tests/otel/test_otelk_core.c src/core/dyn-prng.c ;;
  test-grpck-core)
    _clib_unit "grpck codec simdk compress hash par pool" tests/grpc/test_grpck_core.c -lpthread ;;
  test-arrowk-core)
    local _zstd_pc _zstd_flags=""
    _zstd_pc=$( (command -v brew >/dev/null && brew --prefix --installed zstd 2>/dev/null) || true)
    [ -n "$_zstd_pc" ] && _zstd_pc="$_zstd_pc/lib/pkgconfig"
    if PKG_CONFIG_PATH="$_zstd_pc:${PKG_CONFIG_PATH:-}" pkg-config --exists libzstd 2>/dev/null; then
      _zstd_flags="-DCONFIG_ZSTD $(PKG_CONFIG_PATH="$_zstd_pc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs libzstd)"
      CLIB_CFLAGS="-DCONFIG_ZSTD $(PKG_CONFIG_PATH="$_zstd_pc:${PKG_CONFIG_PATH:-}" pkg-config --cflags libzstd | sed 's/-I/-isystem /g')" \
        _clib_unit "arrowk compress hash par pool" tests/arrow/test_arrowk_core.c $_zstd_flags -lpthread
    else
      _clib_unit "arrowk compress hash par pool" tests/arrow/test_arrowk_core.c -lpthread
    fi ;;
  test-parquetk-core)
    local _zstd_pc _zstd_flags=""
    _zstd_pc=$( (command -v brew >/dev/null && brew --prefix --installed zstd 2>/dev/null) || true)
    [ -n "$_zstd_pc" ] && _zstd_pc="$_zstd_pc/lib/pkgconfig"
    if PKG_CONFIG_PATH="$_zstd_pc:${PKG_CONFIG_PATH:-}" pkg-config --exists libzstd 2>/dev/null; then
      _zstd_flags="-DCONFIG_ZSTD $(PKG_CONFIG_PATH="$_zstd_pc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs libzstd)"
      CLIB_CFLAGS="-DCONFIG_ZSTD $(PKG_CONFIG_PATH="$_zstd_pc:${PKG_CONFIG_PATH:-}" pkg-config --cflags libzstd | sed 's/-I/-isystem /g')" \
        _clib_unit "parquetk compress snappy hash par pool" tests/parquet/test_parquetk_core.c $_zstd_flags -lpthread
    else
      _clib_unit "parquetk compress snappy hash par pool" tests/parquet/test_parquetk_core.c -lpthread
    fi ;;
  test-smppk-sim)
    _clib_unit "smppk" tests/smpp/test_smppk_sim.c ;;
  test-smpp-eng)
    _clib_unit "" tests/smpp/test_smpp_eng.c -std=gnu17 -DCONFIG_NATIVE_MODULES -DCONFIG_NATIVE_MODULE_SMPP -Wno-unused-parameter ;;
  test-mailk-core)
    _clib_unit "mailk idna hash prng" tests/smtp/test_mailk_core.c src/fuzz/fuzz_mailk_reply.c src/libunicode.c src/cutils.c ;;
  test-mailk-sasl)
    _clib_unit "mailk idna hash prng" tests/smtp/test_mailk_sasl.c src/fuzz/fuzz_mailk_sasl.c src/libunicode.c src/cutils.c ;;
  test-mailk-client)
    _clib_unit "mailk idna hash prng" tests/smtp/test_mailk_client.c src/fuzz/fuzz_mailk.c src/libunicode.c src/cutils.c ;;
  test-imapk)
    _clib_unit "imapk mailk idna hash prng" tests/imap/test_imapk.c src/fuzz/fuzz_imapk.c src/libunicode.c src/cutils.c ;;
  test-imap-set)
    _clib_unit "imapk mailk idna hash prng" tests/imap/test_imap_set.c src/fuzz/fuzz_imap_set.c src/modules/imap/imap-set.c src/libunicode.c src/cutils.c ;;
  test-meshk-wire)
    _meshk_unit tests/mesh/test_meshk_wire.c src/fuzz/fuzz_mesh_wire.c ;;
  test-meshk-acl)
    _meshk_unit tests/mesh/test_meshk_acl.c src/fuzz/fuzz_mesh_acl.c ;;
  test-meshk-coord)
    _meshk_unit tests/mesh/test_meshk_coord.c src/fuzz/fuzz_mesh_coord.c ;;
  test-meshk-nat)
    _meshk_unit tests/mesh/test_meshk_nat.c src/fuzz/fuzz_mesh_nat.c ;;
  test-meshk-noise)
    _meshk_unit tests/mesh/test_meshk_noise.c src/fuzz/fuzz_mesh_noise.c ;;
  test-meshk-nopq)
    CLIB_NAME=test_meshk_nopq _meshk_unit tests/mesh/test_meshk_noise.c src/fuzz/fuzz_mesh_noise.c -DDYN_PQK_ABSENT ;;
  test-meshk-wipe)
    local mssl; mssl=$(_ossl_args) || { echo "SKIP: test-meshk-wipe needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
    mkdir -p .obj
    # shellcheck disable=SC2046,SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=c17 -funsigned-char -Wall -Wextra \
      -Isrc/core -Isrc -Dwg_hmac=wt_hmac -Dmk_wipe=wt_wipe -c src/core/meshk/mk-noise.c -o .obj/mk-noise-wt.o $mssl || return 1
    # shellcheck disable=SC2046,SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=c17 -funsigned-char -Wall -Wextra \
      -Isrc/core -Isrc tests/mesh/test_meshk_wipe.c .obj/mk-noise-wt.o src/core/meshk/mk-base.c src/core/dyn-wgcrypto.c src/core/dyn-pqk.c \
      $mssl -lpthread -o .obj/test_meshk_wipe || return 1
    ./.obj/test_meshk_wipe ;;
  test-meshk-oom)
    _meshk_unit tests/mesh/test_meshk_oom.c -include tests/mesh/mk_oom.h ;;
  test-ftpk)
    _clib_unit "ftpk netipk simdk" tests/ftp/test_ftpk.c ;;
  test-mailk-server)
    _clib_unit "mailk idna hash prng" tests/smtp/test_mailk_server.c src/fuzz/fuzz_mailk_srv.c src/libunicode.c src/cutils.c ;;
  test-dkim-core)
    _clib_unit "dkim hash" tests/dkim/test_dkim_core.c src/fuzz/fuzz_dkim.c ;;
  test-ctapk-core)
    _clib_unit "ctapk webauthnk hash" tests/fido/test_ctapk_core.c ;;
  test-webauthn-core)
    _clib_unit "webauthnk hash" tests/webauthn/test_webauthn_core.c -Dmalloc=wt_malloc -include tests/webauthn/wt_oom.h ;;
  test-webrtc-srtp)
    local osslpc
    osslpc=$( (command -v brew >/dev/null && brew --prefix --installed openssl@3.5 2>/dev/null) || true)
    [ -n "$osslpc" ] && osslpc="$osslpc/lib/pkgconfig"
    PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --exists openssl || { echo "SKIP: test-webrtc-srtp needs OpenSSL via pkg-config ALL-SKIP"; exit 0; }
    # shellcheck disable=SC2046
    _clib_unit "" tests/webrtc/test_webrtc_srtp.c src/modules/webrtc/webrtc-srtp.c \
      $(PKG_CONFIG_PATH="$osslpc:${PKG_CONFIG_PATH:-}" pkg-config --cflags --libs openssl) ;;
  test-netipk-core)
    _clib_unit "netipk ctype" tests/netip/test_netipk_core.c ;;
  test-arck-core)
    _clib_unit "arck compress hash par pool" tests/compress/test_arck_core.c -lpthread ;;
  test-cryptok-core)
    _clib_unit "cryptok par pool" tests/crypto/test_cryptok_core.c -lpthread ;;
  test-timek-core)
    _clib_unit "timek ctype" tests/time/test_timek_core.c ;;
  test-docdb-oom)
    mkdir -p .obj
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -funsigned-char \
      -Dmalloc=dd_t_malloc -Dcalloc=dd_t_calloc -Drealloc=dd_t_realloc -Dfree=dd_t_free -Dstrdup=dd_t_strdup -Dstrndup=dd_t_strndup \
      -Isrc/core -Isrc -DDYN_FSYNC_COUNT tests/docdb/test_docdb_oom.c $DOCDB_CORE_SRCS $SIMD_SRCS -lm -lpthread -o .obj/test_docdb_oom || return 1
    ./.obj/test_docdb_oom ;;
  test-dfk-core)
    _clib_unit "dfk" tests/dataframe/test_dfk_core.c src/dtoa.c src/cutils.c src/core/dyn-par.c src/core/dyn-pool.c -lpthread ;;
  test-statk-core)
    _clib_unit "statk mathx par pool" tests/mathx/test_statk_core.c ;;
  test-sigk-core)
    _clib_unit "sigk mathx par pool" tests/mathx/test_sigk_core.c ;;
  test-mathxk-assign)
    _clib_unit "" tests/mathx/test_mathxk_assign.c src/core/mathxk/mathxk-assign.c ;;
  test-geok-core)
    _clib_unit "geok par pool" tests/mathx/test_geok_core.c ;;
  test-lak-core)
    _clib_unit "lak mathx par pool" tests/mathx/test_lak_core.c ;;
  test-tsk-core)
    _clib_unit "tsk lak mathx par pool" tests/ts/test_tsk_core.c ;;
  test-imgk-core)
    local zl=""
    printf "#include <zlib.h>\nint main(void){return 0;}\n" | $(reg_cc) -x c - -lz -o .obj/zlib_probe 2>/dev/null && zl="-lz"
    _clib_unit "imgk compress hash par pool" tests/image/test_imgk_core.c src/core/svg/svg-alloc.c src/core/svg/svg-image-png.c src/core/svg/svg-image-jpeg.c $zl -lpthread ;;
  test-audiok-core)
    _clib_unit "audiok sigk mathx par pool" tests/audio/test_audiok_core.c -lpthread -ldl ;;
  test-audiok-feat)
    _clib_unit "audiok sigk mathx par pool" tests/audio/test_audiok_feat.c -lpthread -ldl ;;
  test-audiok-desc)
    _clib_unit "audiok sigk mathx par pool" tests/audio/test_audiok_desc.c -lpthread -ldl ;;
  test-canvask-core)
    _clib_unit "canvask" tests/canvas/test_canvask_core.c ;;
  test-importmap-core)
    _clib_unit "importmap" tests/importmap/test_importmap_core.c ;;
  test-trfk-core)
    _clib_unit "trfk tensork simdk hash" tests/transformer/test_trfk_core.c -lpthread ;;
  test-pdfk-core)
    _clib_unit "pdfk" tests/pdf/test_pdfk_core.c src/core/dyn-compress.c src/core/dyn-hash.c src/core/dyn-par.c src/core/dyn-pool.c -lpthread ;;
  test-csvx-core)
    _clib_unit "csvx" tests/csv/test_csvx_core.c src/dtoa.c src/cutils.c src/core/dyn-par.c src/core/dyn-pool.c $SIMD_SRCS -lpthread || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer -std=c17 -funsigned-char -Isrc/core -Isrc \
      tests/csv/test_csvx_core.c $(core_lib_srcs csvx) src/dtoa.c src/cutils.c src/core/dyn-par.c src/core/dyn-pool.c $SIMD_SRCS -lm -lpthread -o .obj/test_csvx_core_tsan || return 1
    ./.obj/test_csvx_core_tsan ;;
  test-textdiff-core)
    _clib_unit "textdiff hash" tests/matcher/test_textdiff_core.c ;;
  test-yamlscalar-core)
    _clib_unit "yamlscalar" tests/yaml/test_yamlscalar_core.c ;;
  test-xmlscan-core)
    mkdir -p .obj/xmlscan-simd
    local xo xml_simd_objs=""
    for xo in $SIMD_SRCS src/cutils.c; do
      $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=gnu17 -I. -Isrc \
        -c "$xo" -o ".obj/xmlscan-simd/$(basename "$xo" .c).o" || return 1
      xml_simd_objs="$xml_simd_objs .obj/xmlscan-simd/$(basename "$xo" .c).o"
    done
    # shellcheck disable=SC2086
    _clib_unit "xmlscan" tests/xml/test_xmlscan_core.c $xml_simd_objs ;;
  test-s3-core)
    mkdir -p .obj/s3-simd
    local so s3_simd_objs=""
    for so in $SIMD_SRCS src/cutils.c; do
      $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=gnu17 -I. -Isrc \
        -c "$so" -o ".obj/s3-simd/$(basename "$so" .c).o" || return 1
      s3_simd_objs="$s3_simd_objs .obj/s3-simd/$(basename "$so" .c).o"
    done
    # shellcheck disable=SC2086
    _clib_unit "s3k xmlscan hash codec" tests/s3/test_s3_core.c $s3_simd_objs ;;
  test-httpk-core)
    _clib_unit "httpk" tests/http/test_httpk_core.c src/core/dyn-prng.c -Dmalloc=hk_t_malloc -Drealloc=hk_t_realloc ;;
  test-crawlkit-core)
    mkdir -p .obj/crawlkit-simd
    local co crawl_simd_objs=""
    for co in $SIMD_SRCS src/cutils.c; do
      $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=gnu17 -I. -Isrc \
        -c "$co" -o ".obj/crawlkit-simd/$(basename "$co" .c).o" || return 1
      crawl_simd_objs="$crawl_simd_objs .obj/crawlkit-simd/$(basename "$co" .c).o"
    done
    # shellcheck disable=SC2086
    _clib_unit "crawlkit" tests/scrape/test_crawlkit_core.c $crawl_simd_objs ;;
  test-htmlkit-core)
    mkdir -p .obj/htmlkit-simd
    local so simd_objs=""
    for so in $SIMD_SRCS src/cutils.c src/libunicode.c; do
      $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=gnu17 -I. -Isrc \
        -c "$so" -o ".obj/htmlkit-simd/$(basename "$so" .c).o" || return 1
      simd_objs="$simd_objs .obj/htmlkit-simd/$(basename "$so" .c).o"
    done
    # shellcheck disable=SC2086
    _clib_unit "htmlkit markdown" tests/html/test_htmlkit_core.c $simd_objs ;;
  test-ds-core)
    mkdir -p .obj
    core_c17_each ds $(reg_cc) -std=c17 -pedantic -Wall -Wextra -Werror -Wcast-qual -Wshadow -Wpointer-arith -Wvla -Wformat=2 \
      -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wswitch-enum -Wdouble-promotion -Wwrite-strings -Wundef \
      -Isrc/core || return 1
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/structures/test_ds_core.c $(core_lib_srcs ds) -lm -o .obj/test_ds_core || return 1
    ./.obj/test_ds_core ;;
  test-ds-containers)
    mkdir -p .obj
    core_unity ds || return 1
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) \
      -Wall -Wextra -std=gnu17 -I.obj -Isrc/core \
      tests/structures/test_ds_containers.c -lm -o .obj/test_ds_containers || return 1
    ./.obj/test_ds_containers ;;
  test-ds-algos)
    mkdir -p .obj
    core_unity ds || return 1
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) \
      -Wall -Wextra -std=gnu17 -I.obj -Isrc/core \
      tests/structures/test_ds_algos.c -lm -o .obj/test_ds_algos || return 1
    ./.obj/test_ds_algos ;;
  test-ds-moved)
    mkdir -p .obj
    core_unity ds || return 1
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) \
      -Wall -Wextra -std=gnu17 -I.obj -Isrc/core \
      tests/structures/test_ds_moved.c -lm -o .obj/test_ds_moved || return 1
    ./.obj/test_ds_moved ;;
  test-ds-standalone)
    CC=$(reg_cc) DS_SA_OUT=.obj/ds-standalone bash tests/ds-standalone/run.sh ;;
  test-ds-concurrent)
    mkdir -p .obj
    core_unity ds || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -I.obj -Isrc/core \
      tests/structures/test_ds_concurrent.c -lpthread -lm -o .obj/test_ds_concurrent_tsan || return 1
    ./.obj/test_ds_concurrent_tsan || return 1
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) \
      -Wall -Wextra -std=gnu17 -I.obj -Isrc/core \
      tests/structures/test_ds_concurrent.c -lpthread -lm -o .obj/test_ds_concurrent || return 1
    ./.obj/test_ds_concurrent ;;
  test-oracle-path)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -Isrc -Isrc/core \
      tests/file/oracle_path_core.c src/core/dyn-path.c src/cutils.c -lm -o .obj/oracle_path_core || return 1
    ./.obj/oracle_path_core ;;
  test-oracle-mathx)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -Isrc -Isrc/core \
      tests/mathx/oracle_mathx_tierb.c src/core/dyn-mathx.c src/cutils.c -lm -o .obj/oracle_mathx_tierb || return 1
    ./.obj/oracle_mathx_tierb ;;
  test-mathx-debye)
    _clib_unit "mathx" tests/mathx/test_mathx_debye.c ;;
  test-oracle-dict)
    mkdir -p .obj
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -I. -Isrc -Isrc/core \
      tests/compress/oracle_dict_codec.c src/core/dyn-dict.c src/core/dyn-codec.c src/core/dyn-ac.c \
      src/core/dyn-hash.c $SIMD_SRCS src/cutils.c -lm -o .obj/oracle_dict_codec || return 1
    ./.obj/oracle_dict_codec ;;
  test-ac-caps)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/matcher/test_ac_caps.c src/core/dyn-ac.c -o .obj/test_ac_caps || return 1
    ./.obj/test_ac_caps ;;
  test-dyn-sat)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -Werror -std=c17 -pedantic -Isrc/core \
      tests/core/test_dyn_sat.c -o .obj/test_dyn_sat || return 1
    ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}allocator_may_return_null=1" ./.obj/test_dyn_sat ;;
  persist-seeds)
    mkdir -p .obj src/fuzz/corpus_persist
    # shellcheck disable=SC2086
    $(reg_cc) -O1 -std=gnu17 -Isrc/core -Isrc \
      tests/structures/test_persist_core.c src/core/dyn-persist.c src/core/dyn-hash.c $SIMD_SRCS src/cutils.c \
      -lm -lpthread -o .obj/persist_seeds || return 1
    ./.obj/persist_seeds --emit-seeds src/fuzz/corpus_persist ;;
  docdb-seeds)
    mkdir -p .obj src/fuzz/corpus_docdb
    # shellcheck disable=SC2086
    $(reg_cc) -O1 -std=gnu17 -DDD_FUZZ_EMIT_SEEDS -Isrc/core -Isrc \
      src/fuzz/fuzz_docdb.c $DOCDB_CORE_SRCS $SIMD_SRCS -lm -lpthread -o .obj/docdb_seeds || return 1
    ./.obj/docdb_seeds src/fuzz/corpus_docdb ;;
  test-persist-core)
    mkdir -p .obj
    core_c17_each persist $(reg_cc) -std=c17 -pedantic -Wall -Wextra -Werror -Wcast-qual -Wshadow -Wpointer-arith -Wvla -Wformat=2 \
      -Wimplicit-fallthrough -Wstrict-prototypes -Wmissing-prototypes -Wswitch-enum -Wdouble-promotion -Wwrite-strings -Wundef \
      -Isrc/core || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -DDYN_PERSIST_FAILPOINTS -DDYN_FSYNC_COUNT -Isrc/core -Isrc \
      tests/structures/test_persist_core.c src/core/dyn-persist.c src/core/dyn-hash.c $SIMD_SRCS src/cutils.c \
      -lm -lpthread -o .obj/test_persist_core || return 1
    rm -rf .obj/persist-core-test
    ./.obj/test_persist_core .obj/persist-core-test ;;
  test-ds-btree-oom)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -D_GNU_SOURCE -Isrc/core \
      tests/structures/test_ds_btree_oom.c $(core_lib_srcs ds) $(core_lib_srcs hash) \
      -o .obj/test_ds_btree_oom || return 1
    ./.obj/test_ds_btree_oom ;;
  test-ds-parr)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/structures/test_ds_parr.c -o .obj/test_ds_parr || return 1
    ./.obj/test_ds_parr ;;
  test-par)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_par.c src/core/dyn-par.c src/core/dyn-pool.c -lpthread -o .obj/test_par || return 1
    ./.obj/test_par || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_par.c src/core/dyn-par.c src/core/dyn-pool.c -lpthread -o .obj/test_par_tsan || return 1
    ./.obj/test_par_tsan ;;
  test-pool)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_pool.c src/core/dyn-pool.c -lpthread -o .obj/test_pool || return 1
    ./.obj/test_pool || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_pool.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_tsan || return 1
    ./.obj/test_pool_tsan ;;
  test-pool-fuzz)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
      -Wall -Wextra -Werror -std=gnu17 -Isrc/core \
      tests/core/test_pool_fuzz.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_fuzz || return 1
    ./.obj/test_pool_fuzz || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
      -Wall -Wextra -Werror -std=gnu17 -Isrc/core \
      tests/core/test_pool_fuzz.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_fuzz_tsan || return 1
    DYN_FUZZ_ROUNDS=${DYN_FUZZ_ROUNDS:-8} TSAN_OPTIONS=halt_on_error=1 ./.obj/test_pool_fuzz_tsan ;;
  test-pool-spin)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
      -Wall -Wextra -Werror -std=gnu17 -Isrc/core \
      tests/core/test_pool_spin.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_spin || return 1
    ./.obj/test_pool_spin || return 1
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -DDYN_POOL_RACE_WIDEN \
      -Wall -Wextra -Werror -std=gnu17 -Isrc/core \
      tests/core/test_pool_spin.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_spin_widen || return 1
    ./.obj/test_pool_spin_widen || return 1
    for v in 1cpu:-DDYN_SPIN_NCPU=1 bigspin:-DDYN_SPIN_NS=50000000u; do
      $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer ${v#*:} \
        -Wall -Wextra -Werror -std=gnu17 -Isrc/core \
        tests/core/test_pool_spin.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_spin_${v%%:*} || return 1
      ./.obj/test_pool_spin_${v%%:*} || return 1
    done
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
      -Wall -Wextra -Werror -std=gnu17 -Isrc/core \
      tests/core/test_pool_spin.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_spin_tsan || return 1
    TSAN_OPTIONS=halt_on_error=1 ./.obj/test_pool_spin_tsan ;;
  test-pool-policy)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
      -DPOOL_ELASTIC_MAX=8 -DPOOL_ELASTIC_KEEP_NS=200000000 -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_pool_policy.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_policy || return 1
    ./.obj/test_pool_policy || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
      -DPOOL_ELASTIC_MAX=8 -DPOOL_ELASTIC_KEEP_NS=200000000 -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_pool_policy.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_policy_tsan || return 1
    TSAN_OPTIONS="halt_on_error=1" POOL_POLICY_ONLY=elastic,one,overflow,hol,cancel,tiny ./.obj/test_pool_policy_tsan ;;
  test-pool-stress)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_pool_stress.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_stress || return 1
    POOL_STRESS_SCALE=4 ./.obj/test_pool_stress || return 1
    POOL_STRESS_SCALE=50 POOL_STRESS_ONLY=teardown ./.obj/test_pool_stress || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_pool_stress.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_stress_tsan || return 1
    TSAN_OPTIONS="halt_on_error=1" ./.obj/test_pool_stress_tsan || return 1
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -DDYN_POOL_RACE_WIDEN \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_pool_stress.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_stress_widen || return 1
    POOL_STRESS_SCALE=4 ./.obj/test_pool_stress_widen || return 1
    POOL_STRESS_SCALE=50 POOL_STRESS_ONLY=teardown ./.obj/test_pool_stress_widen || return 1
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -DDYN_POOL_FORCE_GENERIC \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_pool_stress.c src/core/dyn-pool.c -lpthread -o .obj/test_pool_stress_generic || return 1
    POOL_STRESS_SCALE=2 ./.obj/test_pool_stress_generic ;;
  test-pgwire-core)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/postgres/test_pgwire_core.c src/core/dyn-pgwire.c -o .obj/test_pgwire_core || return 1
    ./.obj/test_pgwire_core ;;
  test-dns-codec)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/dns/test_dns_codec.c src/core/dyn-dns.c -o .obj/test_dns_codec || return 1
    ./.obj/test_dns_codec ;;
  sketchk_lsh-seeds)
    mkdir -p src/fuzz/corpus_sketchk_lsh
    printf -- '\007\003\001\000\005\000\003\001\001\002\002\001\002\003\011\011\006\001\007\310\001\002' > src/fuzz/corpus_sketchk_lsh/valid_add_query.bin
    printf -- '\007\003\001\000\001\002\000\050\000\007\377\000\001\002\000\050\000\007\377\000\000\006\144' > src/fuzz/corpus_sketchk_lsh/valid_stop_then_add.bin
    printf -- '\007\003\001\000\002\002\000\062\000\005\377\000\000\005\026\132\007\001\011\011' > src/fuzz/corpus_sketchk_lsh/valid_rebuild.bin
    printf -- '\007\003\001\001\004\000\002\000\062\000\005\377\000\000\000\002\001\001\002\003\004\005\006\001' > src/fuzz/corpus_sketchk_lsh/hostile_alloc_fail.bin
    printf -- '\007\003\001\000\003\000\002\005\001\002\005\001\002\000\001\006\377\377\002\000\012\000\007\377\377\000\007\001\011\011' > src/fuzz/corpus_sketchk_lsh/hostile_duplicate_and_empty.bin ;;
  unicode-width-seeds)
    mkdir -p src/fuzz/corpus_unicode_width
    printf -- '\000\020\001\005hello world, this is ascii text' > src/fuzz/corpus_unicode_width/valid_ascii.bin
    printf -- '\010\010\000\010\344\270\255\346\226\207\345\255\227\347\254\246 abc\343\200\200x' > src/fuzz/corpus_unicode_width/valid_cjk.bin
    printf -- '\000\006\002\003\360\237\221\250\342\200\215\360\237\221\251\342\200\215\360\237\221\247 ok' > src/fuzz/corpus_unicode_width/valid_zwj_family.bin
    printf -- '\000\004\000\001\360\237\207\257\360\237\207\265\360\237\207\272\360\237\207\270\360\237\207\253' > src/fuzz/corpus_unicode_width/valid_flags_odd.bin
    printf -- '\000\005\001\002\360\237\221\215\360\237\217\275 1\357\270\217\342\203\243 \342\235\244\357\270\217 \342\234\224\357\270\216' > src/fuzz/corpus_unicode_width/valid_emoji_selectors.bin
    printf -- '\000\003\000\002\341\204\222\341\205\241\341\206\253 \340\244\225\340\245\215\340\244\267 e\314\201\314\202' > src/fuzz/corpus_unicode_width/valid_hangul_indic_combining.bin
    printf -- '\001\012\003\004\302\241\316\261\342\200\230x\342\200\231' > src/fuzz/corpus_unicode_width/valid_ambiguous.bin
    printf -- '\010\007\000\006a\r\nb\tc\r\r\nd\tef\n\ng' > src/fuzz/corpus_unicode_width/valid_crlf_tab.bin
    printf -- '\000\005\000\001\377\300\200\355\240\200\360\237\221\364\220\200\200\340\200\200\302 \343\200' > src/fuzz/corpus_unicode_width/hostile_invalid_utf8.bin
    printf -- '\200\000\000\000ab c' > src/fuzz/corpus_unicode_width/hostile_poll_big_repeat.bin
    printf -- '\200\000\000\000\314\201' > src/fuzz/corpus_unicode_width/hostile_poll_one_cluster.bin
    printf -- '\102\003\000\000hello wide\344\270\255\346\226\207 tail' > src/fuzz/corpus_unicode_width/hostile_ascii_transform.bin
    printf -- '\070\001\000\000aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa \344\270\255\344\270\255\344\270\255' > src/fuzz/corpus_unicode_width/hostile_wrap_hard_trim.bin ;;
  markdown-seeds)
    mkdir -p src/fuzz/corpus_markdown
    printf -- '\001\000\001\001# T\n\nan *em* **strong** `c` [l](http://a.b "t")\n\n- a\n- b\n\n1. one\n2) two\n\n> q\n\n```js\nx < 1\n```\n\nsetext\n===\n---\n' > src/fuzz/corpus_markdown/valid_blocks.bin
    printf -- '\001\000\001\001|a|b|\n|:-|-:|\n|1\\|x|2|\n\n[ref]: /r "T"\n[ref] ![i](/p.png) ~~del~~ <http://x.y> <a@b.cd>  \nhard\r\n\tcode\n' > src/fuzz/corpus_markdown/valid_table_refs.bin
    printf -- '\000\001\000\003\002\001\004\007\002\005\000\006\003\010\001\002\011\004\000\005\007\001\003\002\006\010\000\001\002\003\004\005\006\007\010\011' > src/fuzz/corpus_markdown/valid_model.bin
    printf -- '\001\001\001\000\000\007\010\013\044\006\002\002\014\015\031\036\042\043\055\060\061\027\031' > src/fuzz/corpus_markdown/valid_tokens.bin
    printf -- '\001\000\001\000[x](javascript:alert(1)) [y](JaVaScRiPt&#58;x) [z](&#x6A;avascript:1) ![d](data:text/html,x) <vbscript:x> [a]: javascript:1\n[a]' > src/fuzz/corpus_markdown/hostile_url_schemes.bin
    printf -- '\001\000\000\001<div onclick="x">\n<script>x</script>\n</div>\n<!-- <?x <![CDATA[ ]]> <a href=\047' > src/fuzz/corpus_markdown/hostile_raw_html.bin
    printf -- '\001\000\001\000> > > > > > > > > > - - - - - [[[[[[[[![![![**********_______`````\000&#0;&#xFFFFFFFF;\377\300' > src/fuzz/corpus_markdown/hostile_nesting_nul.bin ;;
  dns-seeds)
    mkdir -p src/fuzz/corpus_dns
    printf -- '\002\000\010\000\000\000\050\050\050\050\050\050\050\050\050' > src/fuzz/corpus_dns/hostile_enc_long_labels.bin
    printf -- '\001\000\020\000\007\007\077\077\077\077\077\077\077\077\077\077\077\077\077\077\077\077' > src/fuzz/corpus_dns/hostile_gen_long_chain.bin
    printf -- '\000\000\002\001\000\000\001\000\000\000\000\000\000\077aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\077aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\077aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa>aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\000\000\001\000\001' > src/fuzz/corpus_dns/hostile_raw_256_octets.bin
    printf -- '\000\000\002\001\000\000\001\000\000\000\000\000\000\077aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\077aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\077aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\077aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\000\000\001\000\001' > src/fuzz/corpus_dns/hostile_raw_257_octets.bin
    printf -- '\000\000\004\050\000\000\001\000\000\000\000\000\000\003www\007example\003com\000\000\001\000\001' > src/fuzz/corpus_dns/hostile_raw_opcode_notify.bin
    printf -- '\000\000\006\201\200\000\001\000\001\000\000\000\000\003www\007example\003com\000\000\001\000\001\300\014\000\001\000\001\000\000\000<\377\377\001' > src/fuzz/corpus_dns/hostile_raw_rdlen_forged.bin
    printf -- '\000\000\005\201\200\000\002\000\000\000\000\000\000\003www\007example\003com\000\000\001\000\001\003www' > src/fuzz/corpus_dns/hostile_raw_second_question_short.bin
    printf -- '\000\000\001\001\000\000\001\000\000\000\000\000\000\300\014\000\001\000\001' > src/fuzz/corpus_dns/hostile_raw_self_ptr.bin
    printf -- '\000\000\003\201\200\000\001\000\001\000\000\000\000\003www\007example\003com\000\000\001\000\001\300\014\000\001\000\001\200\000\000\001\000\004\001\002\003\004' > src/fuzz/corpus_dns/hostile_raw_ttl_top_bit.bin
    printf -- '\002\001\003\001\002\003wwwexamplecom' > src/fuzz/corpus_dns/valid_enc_query.bin
    printf -- '\001\002\005\003\001abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz' > src/fuzz/corpus_dns/valid_gen_compressed.bin
    printf -- '\000\0224\001\000\000\001\000\000\000\000\000\000\003www\007example\003com\000\000\001\000\001' > src/fuzz/corpus_dns/valid_raw_query.bin
    printf -- '\000\0224\201\200\000\001\000\001\000\000\000\000\003www\007example\003com\000\000\001\000\001\300\014\000\001\000\001\000\000\000<\000\004\135\270\330\042' > src/fuzz/corpus_dns/valid_raw_response.bin
    ;;
  s3-seeds)
    mkdir -p src/fuzz/corpus_s3
    printf -- '\000\001\000a b/c\0452Fd\053e\045zz\0454' > src/fuzz/corpus_s3/valid_uri.bin
    printf -- '\000\000\001\045\0452\0452G' > src/fuzz/corpus_s3/hostile_uri_cut.bin
    printf -- '\001\003\002\004ab/c\0452F\011xFoo\006va  l\011\001a\003k=v' > src/fuzz/corpus_s3/valid_sign.bin
    printf -- '\001\007\007\003\003\003\003\003\003\003\003\003\003\003\003\003\003\003\003\003\003\003' > src/fuzz/corpus_s3/hostile_sign_dup_headers.bin
    printf -- '\002\001\001\002\003\000\001\004\002\005\006\007\010\011' > src/fuzz/corpus_s3/valid_xml_model.bin
    printf -- '\002\000<ListBucketResult xmlns=\042http://s3.amazonaws.com/doc/2006-03-01/\042><Contents><Key>a\046amp\073b</Key></Contents><Contents><Key>c</Key></Contents></ListBucketResult>' > src/fuzz/corpus_s3/valid_xml_raw.bin
    printf -- '\002\000<\041DOCTYPE a \133<\041ENTITY x \042y\042>\135><a>\046x\073</a>' > src/fuzz/corpus_s3/hostile_xml_doctype.bin
    printf -- '\002\000<a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a><a>' > src/fuzz/corpus_s3/hostile_xml_deep.bin
    printf -- '\002\000<a><b></a></b>' > src/fuzz/corpus_s3/hostile_xml_mismatch.bin
    printf -- '\002\000<a><\041\133CDATA\133x\135\135\135\135><\041\133CDATA\133>\135\135></a>' > src/fuzz/corpus_s3/hostile_xml_cdata.bin
    printf -- '\003\001\000\001\006\000\000\000\001\001\002\001\000\003\001\005\007\001\002\004\000\004\001\005\002\000' > src/fuzz/corpus_s3/valid_ini.bin
    printf -- '\003\000\000\000\005\000\001\001\004\004\006\001\001\001\011\005\001\002\001\002\005\003\003\003' > src/fuzz/corpus_s3/hostile_ini_comment.bin
    printf -- '\004\001\001\003\000\001\005\000\007\001\002\003\004\005\006\007\010\011\000\001\001\002\003\004\005' > src/fuzz/corpus_s3/valid_json_model.bin
    printf -- '\004\000\173\042AccessKeyId\042:\042a\042,\042Token\042:\042\134ud800\134u00' > src/fuzz/corpus_s3/hostile_json_raw.bin
    printf -- '\004\003\173\042a\042:\173\042a\042:\042x\042\175,\042a\042:\133\042y\042\135\175' > src/fuzz/corpus_s3/hostile_json_nested.bin
    printf -- '\005\050\002\035\027\073\073\003\036\0012013-05-24T00:00:00Z' > src/fuzz/corpus_s3/valid_time.bin
    printf -- '\005\036\002\035\014\000\000\000\000\0001900-02-29T00:00:00.Z' > src/fuzz/corpus_s3/hostile_time_leap.bin
    printf -- '\006\303\277\002\303\277\303\277\001\024\050' > src/fuzz/corpus_s3/valid_frame.bin
    printf -- '\006\000\000\303\277\303\277\001\0351' > src/fuzz/corpus_s3/hostile_frame_unit_chunk.bin
    printf -- '\007\002\003123456789' > src/fuzz/corpus_s3/valid_sum.bin
    printf -- '\007\000\001aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa' > src/fuzz/corpus_s3/hostile_sum_split.bin
    ;;
  httpk-seeds)
    mkdir -p src/fuzz/corpus_httpk
    printf -- '\0031fffffffffffff\015\012' > src/fuzz/corpus_httpk/hostile_chunk_overflow.bin
    printf -- '\0030\015\012\012X: y\015\012\015\012' > src/fuzz/corpus_httpk/hostile_chunk_trailer_lf.bin
    printf -- '\0030\015\012\000X: y\015\012\015\012' > src/fuzz/corpus_httpk/hostile_chunk_trailer_nul.bin
    printf -- '\001HTTP/1.1 200 OK\015\012Content-Length: 18446744073709551616\015\012\015\012' > src/fuzz/corpus_httpk/hostile_head_cl_overflow.bin
    printf -- '\001HTTP/1.1 200 OK\015\012Content-Length: 5\015\012Transfer-Encoding: chunked\015\012\015\012' > src/fuzz/corpus_httpk/hostile_head_cl_te.bin
    printf -- '\001HTTP/1.1 200 OK\015\012Content-Type: a\015\012content-type: b\015\012\015\012' > src/fuzz/corpus_httpk/hostile_head_dup.bin
    printf -- '\001HTTP/1.1 200 OK\015\012A: b\015\012 c\015\012\015\012' > src/fuzz/corpus_httpk/hostile_head_fold.bin
    printf -- '\005id: a\000b\012data\015\015\012data: y\015' > src/fuzz/corpus_httpk/hostile_sse_nul_id_cr.bin
    printf -- '\003005;x=\0421\042\015\012hello\015\0120 \011\015\012T: v\015\012\015\012HTTP/1.1' > src/fuzz/corpus_httpk/valid_chunk.bin
    printf -- '\006\033\001\034\002\030;<' > src/fuzz/corpus_httpk/valid_date.bin
    printf -- '\002\004\001\377\002\003\000\001\002\001\000\001' > src/fuzz/corpus_httpk/valid_gen_chunk.bin
    printf -- '\000\005\003\001\002\004\001\000\007\002\003' > src/fuzz/corpus_httpk/valid_gen_head.bin
    printf -- '\004\027\001\005\010\002\014\017\001\022\002' > src/fuzz/corpus_httpk/valid_gen_sse.bin
    printf -- '\001HTTP/1.1 200 OK\015\012Content-Length: 5\015\012Connection: close\015\012\015\012' > src/fuzz/corpus_httpk/valid_head_cl.bin
    printf -- '\001HTTP/1.0 204 \015\012Transfer-Encoding: gzip, chunked\015\012Connection: keep-alive\015\012\015\012' > src/fuzz/corpus_httpk/valid_head_te.bin
    printf -- '\005\357\273\277event: e\015\012id: 7\015\012retry: 250\015\012data: x\015\012\015\012' > src/fuzz/corpus_httpk/valid_sse.bin
    printf -- '\0105 \015\012hello\015\0120\015\012\015\012' > src/fuzz/corpus_httpk/hostile_strict_bws.bin
    printf -- '\0105;a = \042q\134\042x\042 ;c\015\012hello\015\0120\015\012X-T: v\015\012\015\012' > src/fuzz/corpus_httpk/valid_strict_ext.bin
    printf -- '\007\001\002\003\004\005\006\007\010\011\012' > src/fuzz/corpus_httpk/valid_gen_strict.bin
    printf -- '\011chunked;a=1, ,CHUNKED' > src/fuzz/corpus_httpk/hostile_te_param.bin
    ;;
  pgwire-seeds)
    mkdir -p src/fuzz/corpus_pgwire
    printf -- '\000D\000\000\000\016\000\002\177\377\377\377ab' > src/fuzz/corpus_pgwire/hostile_raw_column_past.bin
    printf -- '\000Z\000\000\000\003I' > src/fuzz/corpus_pgwire/hostile_raw_len3.bin
    printf -- '\000\000\003\000\000\000\377\377\377\377\377\377\377\377' > src/fuzz/corpus_pgwire/hostile_raw_null_run.bin
    printf -- '\000T\000\000\000\012\000\002ab\000\000\000' > src/fuzz/corpus_pgwire/hostile_raw_rowdesc_short.bin
    printf -- '\001\000\000\050\050\050\050\050\050\050\050\050\050\050\050' > src/fuzz/corpus_pgwire/hostile_stream_wide.bin
    printf -- '\003\000\000\000\000\000\000\000\001\000\005\000\000\000\000' > src/fuzz/corpus_pgwire/hostile_values_int8_edge.bin
    printf -- '\002\005\003\001abcdefghijklmnopqrstuvwxyz\377\376' > src/fuzz/corpus_pgwire/valid_mutated.bin
    printf -- '\000D\000\000\000\024\000\003\000\000\000\002hi\377\377\377\377\000\000\000\000' > src/fuzz/corpus_pgwire/valid_raw_datarow.bin
    printf -- '\000E\000\000\0000SERROR\000C42P01\000Mrelation \042x\042 does not exist\000\000' > src/fuzz/corpus_pgwire/valid_raw_error.bin
    printf -- '\000T\000\000\000\033\000\001id\000\000\000@\001\000\001\000\000\000\027\000\004\377\377\377\377\000\001' > src/fuzz/corpus_pgwire/valid_raw_rowdesc.bin
    printf -- '\001\013\001\005abcdefghijklmnopqrstuvwxyz0123456789\001\002\003\004\005' > src/fuzz/corpus_pgwire/valid_stream.bin
    printf -- '\003\020\001\002\003\004\005\006\007\010\011\012\013\014\015\016\017\020\000\000\000\001\000\001' > src/fuzz/corpus_pgwire/valid_values.bin
    printf -- '\004\001\000\002\000\001\000\000' > src/fuzz/corpus_pgwire/valid_copy_response.bin
    printf -- '\004\000\000\001\000\001' > src/fuzz/corpus_pgwire/hostile_copy_text_binary_col.bin
    printf -- '\035\277' > src/fuzz/corpus_pgwire/hostile_rng_exhausted_input.bin
    ;;
  test-redis-resp-codec)
    # -Isrc and dtoa.c: dyn-resp.c uses js_atod for a correctly-rounded,
    # locale-free float parse. A standalone target inherits NONE of the main
    # build's include paths or objects, so it must name them itself.
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core -Isrc \
      tests/redis/test_resp_codec.c src/core/dyn-resp.c src/dtoa.c src/cutils.c \
      -o .obj/test_resp_codec -lm || return 1
    ./.obj/test_resp_codec ;;
  net-seeds)
    mkdir -p src/fuzz/corpus_net
    printf -- '\003\001\001\003\002\001\001\001\001\000\003\000\000\000\000\000aaaaabaaaabaaab' > src/fuzz/corpus_net/hostile_frame_hold.bin
    printf -- '\001\0522\015\012\043x\015\012,1e\015\012' > src/fuzz/corpus_net/hostile_raw_bool.bin
    printf -- '\001\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012\0521\015\012:1\015\012' > src/fuzz/corpus_net/hostile_raw_deep.bin
    printf -- '\001\0449223372036854775807\015\012ab\015\012' > src/fuzz/corpus_net/hostile_raw_hugebulk.bin
    printf -- '\001:9223372036854775808\015\012' > src/fuzz/corpus_net/hostile_raw_intover.bin
    printf -- '\000\000\034\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001' > src/fuzz/corpus_net/hostile_tree_deep.bin
    printf -- '\002\004\005\003SET\001k\377\012\015\012' > src/fuzz/corpus_net/valid_cmd.bin
    printf -- '\003\001\000\001\001\004\003\001\002\000\020\001\001ab\015\012cab\012abcab\015\012' > src/fuzz/corpus_net/valid_frame_delim.bin
    printf -- '\003\000\001\002\001\003\000\020\003\001\000\001\001\000\000\000\004abcd\000\002xy' > src/fuzz/corpus_net/valid_frame_length.bin
    printf -- '\001\0523\015\012\0443\015\012SET\015\012\0451\015\012+k\015\012:1\015\012\1741\015\012+ttl\015\012:5\015\012,-inf\015\012' > src/fuzz/corpus_net/valid_raw_attr.bin
    printf -- '\001>2\015\012=7\015\012txt:abc\015\012\0501234567890123456789012\015\012' > src/fuzz/corpus_net/valid_raw_push.bin
    printf -- '\000\007\013\002\010abcdefghijklmnopqrstuvwxyz0123456789' > src/fuzz/corpus_net/valid_tree.bin
    ;;
  oauth2-seeds)
    mkdir -p src/fuzz/corpus_oauth2
    printf -- '\000\002abc===' > src/fuzz/corpus_oauth2/hostile_bearer_pad3.bin
    printf -- '\050\015===' > src/fuzz/corpus_oauth2/hostile_bearer_strict_4103.bin
    printf -- '\010\002abc===' > src/fuzz/corpus_oauth2/hostile_bearer_strict_pad3.bin
    printf -- '\005\002\000ab\001cd\015\012ef' > src/fuzz/corpus_oauth2/hostile_ctl_extra.bin
    printf -- '\017\020eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.c2ln' > src/fuzz/corpus_oauth2/hostile_jwt.bin
    printf -- '\004\001\000x\000y' > src/fuzz/corpus_oauth2/hostile_nul_key.bin
    printf -- '\017\207invalid_token' > src/fuzz/corpus_oauth2/hostile_www_strict_65.bin
    printf -- 'G\001xrealm---description-----https://e.x/a b' > src/fuzz/corpus_oauth2/hostile_www_uri_space.bin
    printf -- '\005\006client/cb/pathread writestate-xyz' > src/fuzz/corpus_oauth2/valid_auth_url.bin
    printf -- '\010\005abc==' > src/fuzz/corpus_oauth2/valid_bearer_strict.bin
    printf -- '\000\005abcDEF-._\176+/==' > src/fuzz/corpus_oauth2/valid_bearer.bin
    printf -- '\003\011client:id\045secret+x \303\251' > src/fuzz/corpus_oauth2/valid_client_auth.bin
    printf -- '\001\003read write openid' > src/fuzz/corpus_oauth2/valid_scope.bin
    printf -- '\004\004codeAredirectBextra' > src/fuzz/corpus_oauth2/valid_token_body.bin
    printf -- '\006\017mF_9.B5f-4.1JqM\173\042access_token\042:\042mF_9.B5f-4.1JqM\042,\042token_type\042:\042Bearer\042,\042expires_in\042:3600\175' > src/fuzz/corpus_oauth2/valid_token_response.bin
    printf -- '\002\020dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk0123456' > src/fuzz/corpus_oauth2/valid_verifier.bin
    printf -- '\367\015invalid_tokenexample realmThe token expiredhttps://e.example/doread write' > src/fuzz/corpus_oauth2/valid_www_full.bin
    printf -- '\017\201invalid_token' > src/fuzz/corpus_oauth2/valid_www_strict_64.bin
    ;;
  test-postgres-scram)
    # the dyn-simd-stub.c the first shape once compiled is gone, so the first
    # attempt fails silently and the SIMD-sources shape runs -- same as before
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/postgres/test_scram.c src/core/dyn-scram.c src/core/dyn-hash.c \
      src/core/dyn-codec.c src/core/dyn-prng.c src/core/dyn-simd-stub.c \
      -o .obj/test_scram 2>/dev/null || \
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core -Isrc \
      tests/postgres/test_scram.c src/core/dyn-scram.c src/core/dyn-hash.c \
      src/core/dyn-codec.c src/core/dyn-prng.c $SIMD_SRCS \
      -o .obj/test_scram || return 1
    ./.obj/test_scram ;;
  test-timer)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -Wall -Wextra -std=gnu17 -Isrc/core \
      tests/core/test_timer.c src/core/dyn-timer.c -o .obj/test_timer || return 1
    ./.obj/test_timer ;;
  test-bc-read-safety)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_bc_read_safety.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_bc_read_safety || return 1
    ./.obj/test_bc_read_safety ;;
  test-bc-regexp)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_bc_regexp.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_bc_regexp || return 1
    ./.obj/test_bc_regexp ;;
  test-bc-operands)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_bc_operands.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_bc_operands || return 1
    ./.obj/test_bc_operands ;;
  test-bc-operands-switch)
    mkdir -p .obj
    _ctest_engine_san_switch_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_bc_operands.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_bc_operands_switch || return 1
    ./.obj/test_bc_operands_switch ;;
  test-bc-census)
    mkdir -p .obj
    _ctest_engine_rel_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fno-omit-frame-pointer -Wall -Wextra -Wno-unused-parameter -Werror \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_bc_census.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_bc_census || return 1
    ./.obj/test_bc_census ;;
  scram-seeds)
    mkdir -p src/fuzz/corpus_scram
    printf -- '\000\242\001\000\004\010\004pwpwsaltsaltsfxs\003\000' > src/fuzz/corpus_scram/hostile_gen_iters.bin
    printf -- '\002\007\000\004\004\010\004pwpwsaltsaltsfxs\003\003' > src/fuzz/corpus_scram/hostile_gen_lastbit.bin
    printf -- '\000\303\003\000\004\010\004pwpwsaltsaltsfxs\003\000' > src/fuzz/corpus_scram/hostile_gen_missing.bin
    printf -- '\000\201\005\000\004\010\004pwpwsaltsaltsfxs\003\000' > src/fuzz/corpus_scram/hostile_gen_nonce.bin
    printf -- '\003e=invalid-proof\012' > src/fuzz/corpus_scram/hostile_raw_e.bin
    printf -- '\003r=\001a,s=QQ==,i=1\012e=other-error' > src/fuzz/corpus_scram/hostile_raw_final_e.bin
    printf -- '\003r=\001a,s=QQ==,i=0000000016\012' > src/fuzz/corpus_scram/hostile_raw_iters.bin
    printf -- '\003m=ext,r=\001a,s=QQ==,i=1\012' > src/fuzz/corpus_scram/hostile_raw_m.bin
    printf -- '\003r=AAAAAAAAAAAAAAAAAAAAAAAAAA,s=QQ==,i=1\012' > src/fuzz/corpus_scram/hostile_raw_nonce.bin
    printf -- '\003r=\001a,s=Q,i=1\012' > src/fuzz/corpus_scram/hostile_raw_salt.bin
    printf -- '\001\003\000\021\004 \020pass0123456789abcdef0123456789abcdefsuffixsuffixsuffix\001\020\002\011\007' > src/fuzz/corpus_scram/valid_gen_short.bin
    printf -- '\000\001\000\000\006\020\010pencilSALTSALTSALTSALTsuffix12\003\000' > src/fuzz/corpus_scram/valid_gen.bin
    printf -- '\003r=\001xyz,s=QUJDRA,i=1,x=ext\012x=1,v=\002' > src/fuzz/corpus_scram/valid_raw_unpadded.bin
    printf -- '\003r=\001abc,s=QUJDRA==,i=2\012v=\002' > src/fuzz/corpus_scram/valid_raw.bin
    ;;
  lineedit-seeds)
    rm -rf src/fuzz/corpus_lineedit; mkdir -p src/fuzz/corpus_lineedit
    printf -- '\000\001\000\005\000\006\245\002\245\015\245\016' > src/fuzz/corpus_lineedit/valid_edit.bin
    printf -- '\000\001\000\005\245\011\245\016\245\026\245\025' > src/fuzz/corpus_lineedit/valid_kill_yank.bin
    printf -- '\000\001\000\005\000\006\245\025\245\025\245\026' > src/fuzz/corpus_lineedit/valid_undo_redo.bin
    printf -- '\000\001\000\005\000\004\245\005\245\021\245\022\245\023\245\024' > src/fuzz/corpus_lineedit/valid_words_case.bin
    printf -- '\002\001\000\031\000\034\245\001\245\000\245\002' > src/fuzz/corpus_lineedit/valid_multiline.bin
    printf -- '\001\001\000\005\245\052\245\003\245\013\245\026\245\033' > src/fuzz/corpus_lineedit/valid_vi.bin
    printf -- '\000\001\007\002\007\000\007\001\245\057\245\057\245\064' > src/fuzz/corpus_lineedit/valid_history_search.bin
    printf -- '\020\001\000\005\245\054\245\054\245\072' > src/fuzz/corpus_lineedit/valid_completion_menu.bin
    printf -- '\100\001\000\005\245\002\245\013\007\000' > src/fuzz/corpus_lineedit/valid_password.bin
    printf -- '\000\001\340\010\377\300\257\355\240\200\364\220\245\002\340\040\360\237\230\200\360\237\230\200\360\237\230\200\360\237\230\200\360\237\230\200\245\026' > src/fuzz/corpus_lineedit/hostile_utf8.bin
    printf -- '\000\004\000\044\000\044\000\044\245\016\245\016\200\011\000\044\245\026' > src/fuzz/corpus_lineedit/hostile_limit_small.bin
    printf -- '\000\001\000\033\000\034\000\035\000\036\000\037\000\040\000\041\245\002\245\003\245\000\245\001\245\011' > src/fuzz/corpus_lineedit/hostile_graphemes.bin
    printf -- '\020\000\000\172\245\000\322\320\322\322\000\322\267\000\267\261\067\176\267\176\267\267' > src/fuzz/corpus_lineedit/hostile_yank_bell_chain.bin
    { printf -- '\000\001'; i=0; while [ $i -lt 70 ]; do printf -- '\000\000\245\012'; i=$((i+1)); done; } > src/fuzz/corpus_lineedit/valid_kill_overflow.bin
    ;;
  termmd-seeds)
    rm -rf src/fuzz/corpus_termmd; mkdir -p src/fuzz/corpus_termmd
    printf -- '\000\000\001\001\001\030\005\000\001\000\001\002\003\001\004\002\000\005\001\006\003\000\007\004\001\010\011\005\000\006\002\002\001\000\003' > src/fuzz/corpus_termmd/valid_model.bin
    printf -- '\000\003\001\000\001\040\004\006\000\002\001\001\002\003\001\002\000\002\011\012\013\001' > src/fuzz/corpus_termmd/valid_model_table.bin
    printf -- '\001\001\001\001\001\001\047\001\000\002\031\032\033\034\040\041\042\043\060\061\062\063\012\013' > src/fuzz/corpus_termmd/valid_tokens.bin
    printf -- '\001\002\001\001\001\001\077\000# t\n[a](http://e/\033\007) &#x9b;m \033]8;;x\033\\ <javascript:x>\n> - \302\233 \377 \355\240\200\n|a|\n|-|\n' > src/fuzz/corpus_termmd/hostile_raw.bin
    ;;
  termfmt-seeds)
    rm -rf src/fuzz/corpus_termfmt; mkdir -p src/fuzz/corpus_termfmt
    printf -- '\000\002\002\001\003\000\001\002\003\004\005\006\007\010\011\012\013\014\015\016\017\001\002\003\004\005\006\007\010\011\012' > src/fuzz/corpus_termfmt/valid_table.bin
    printf -- '\001\005\006\001\001\010\011\012\013\014\015\017\006\000\001\002\031\001\003\001\001\000\000\001\000\002\003\004\005\006\007\010' > src/fuzz/corpus_termfmt/valid_wide_bordered.bin
    printf -- '\002\020\033\133\062\112\000\011\012\177\302\233\350\200\377\355\240\200\033\135\070\073\073\150\033\134' > src/fuzz/corpus_termfmt/hostile_bytes.bin
    printf -- '\003\007\310\001\310\100\001\062\000\010\000\144\000\001\005\000\003\001\005\001\011\012\050' > src/fuzz/corpus_termfmt/valid_fit_live.bin
    ;;
  prompt-seeds)
    rm -rf src/fuzz/corpus_prompt; mkdir -p src/fuzz/corpus_prompt
    printf -- '\000\000\000\003\003\000\001\002\001\002\003\004\001\001\014\001\000\002\000\001\060\061\100\300\005' > src/fuzz/corpus_prompt/valid_single.bin
    printf -- '\000\003\015\004\003\000\001\002\001\002\003\004\001\001\014\001\002\005\006\001\036\060\067\100\240\002\240\003\260\001\070' > src/fuzz/corpus_prompt/valid_multi_limits.bin
    printf -- '\000\000\000\006\001\017\001\001\021\001\002\014\011\001\001\020\001\001\007\001\002\000\017\001\040\141\101\200\010' > src/fuzz/corpus_prompt/hostile_utf8_items.bin
    printf -- '\001\002\000\001\006\000\007\001\002\014\001\011\001\003\000\001\004\012' > src/fuzz/corpus_prompt/valid_fuzzy_pair.bin
    printf -- '\001\004\000\001\002\003\005\003\014\015\016\003\001\000\002\004\005\001\002\003\007\010\011' > src/fuzz/corpus_prompt/valid_fuzzy_case_wide.bin
    printf -- '\002\012\002\000\015\011\003\016\011\007\021\003\005\010\001\007' > src/fuzz/corpus_prompt/valid_parse.bin
    printf -- '\002\030\014\006\006\010\012\005\002\011\011\012\010\012\012\012\010\006' > src/fuzz/corpus_prompt/hostile_parse_ranges.bin
    printf -- '\003\001\003\000\002\000\001\002\001\003\003\004\005\001\002\014\001\000\002\000\001\060\061\300' > src/fuzz/corpus_prompt/valid_robust_alloc.bin
    printf -- '\003\005\000\002\001\000\001\002\001\003\003\004\005\001\002\014\001\000\002\000\001\060\061\300' > src/fuzz/corpus_prompt/valid_robust_poll.bin
    printf -- '\003\011\017\003\000\001\002\001\002\003\004\001\001\014\001\000\002\000\001\060\061\300' > src/fuzz/corpus_prompt/valid_robust_none.bin
    ;;
  vtparse-seeds)
    rm -rf src/fuzz/corpus_vtparse; mkdir -p src/fuzz/corpus_vtparse
    printf -- '\000\001\002plain \033[1;31mred\033[0m \033[38:2::1:2:3m\033[4:3m text\r\n' > src/fuzz/corpus_vtparse/valid_sgr.bin
    printf -- '\000\003\004\033]0;title\007\033]8;;http://x\033\\link\033]8;;\033\\' > src/fuzz/corpus_vtparse/valid_osc.bin
    printf -- '\000\005\006\033P1;2|data\033\\\033_Gf=24;AAAA\033\\\033^pm\033\\\033Xsos\033\\' > src/fuzz/corpus_vtparse/valid_strings.bin
    printf -- '\001\007\010\2331;31m\235' > src/fuzz/corpus_vtparse/valid_c1_a.bin
    printf -- '\001\007\010\2350;t\234\220q ab\234\237Gx\234' >> src/fuzz/corpus_vtparse/valid_c1_a.bin
    printf -- '\000\011\012h\303\251llo \342\202\254 \360\237\230\200' > src/fuzz/corpus_vtparse/valid_utf8.bin
    printf -- '\000\013\014\033[1\030m\033]0;t\030x\033P1q\032y\033[2\032m' > src/fuzz/corpus_vtparse/hostile_cancel.bin
    printf -- '\002\015\016\033]0;xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\007\033[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32;33;34m\033Pqyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy\033\\' > src/fuzz/corpus_vtparse/hostile_overflow.bin
    printf -- '\000\017\020\377\300\257\355\240\200\364\220\200\200\342\202' > src/fuzz/corpus_vtparse/hostile_utf8.bin
    printf -- '\000\021\022\033]0;a\033]1;b\007\033P1q\033\033\\\033[1;2\033[3m' > src/fuzz/corpus_vtparse/hostile_esc_in_string.bin
    printf -- '\006\023\024\033Pq\303\251\342\202\254\360\237\230\200\033\\' > src/fuzz/corpus_vtparse/hostile_dcs_utf8.bin
    printf -- '\000\025\026\033[:1m\033[1:2:3:4:5:6:7:8:9:10m\033[?1;2$p\033[>1c\033[!!!!!p\033     A' > src/fuzz/corpus_vtparse/hostile_params.bin
    ;;
  args-seeds)
    rm -rf src/fuzz/corpus_args; mkdir -p src/fuzz/corpus_args
    printf -- '\000-a\000-n5\000--name=x\000file\000' > src/fuzz/corpus_args/valid_basic.bin
    printf -- '\000-abc\000-vvv\000-n-3\000-sfoo\000-l1,2\000-cgreen\000x\000' > src/fuzz/corpus_args/valid_clusters.bin
    printf -- '\000--beta\000--no-beta\000--num=5\000--color\000red\000--ratio=.5\000--list=a,b\000--imp\000s\000' > src/fuzz/corpus_args/valid_long.bin
    printf -- '\000--all\000--\000--num\000-x\000-\000' > src/fuzz/corpus_args/valid_dashdash.bin
    printf -- '\001--ver\000--verb\000--na=x\000src\000--he\000' > src/fuzz/corpus_args/valid_abbrev.bin
    printf -- '\002-a\000src\000-b\000--\000' > src/fuzz/corpus_args/valid_posix.bin
    printf -- '\000--num=99999999999999999999\000--ratio=1e400\000--num=+0007\000-5\000-.5\000-5e\000-+5\000z\000' > src/fuzz/corpus_args/hostile_numbers.bin
    printf -- '\000-\377\000--\303\251\000-\303\251\000\377\000s\000' > src/fuzz/corpus_args/hostile_bytes.bin
    printf -- '\000--list=,,\000--list=\000--color=pink\000--once=1\000--once=2\000s\000' > src/fuzz/corpus_args/hostile_values.bin
    printf -- '\200\000\024' > src/fuzz/corpus_args/valid_text_20.bin
    printf -- '\200\000\120' > src/fuzz/corpus_args/valid_text_80.bin
    printf -- '\200\003\350' > src/fuzz/corpus_args/valid_text_1000.bin
    printf -- '\100\005\002\001\003\001\002\000\001\005\003\001\000\000\002\001\004\000\000\000\001\002\003\004\005\006\007--a\000x\000' > src/fuzz/corpus_args/valid_randspec.bin
    printf -- '\100\011\001\002\377\377\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001--a=1\000--b\000' > src/fuzz/corpus_args/hostile_randspec.bin
    ;;
  cellgrid-seeds)
    rm -rf src/fuzz/corpus_cellgrid; mkdir -p src/fuzz/corpus_cellgrid
    printf -- '\000\003\007\001\002\004\006\010\012\014\020\031\044\100\200\377\017\033\002\005\011' > src/fuzz/corpus_cellgrid/valid_replay_small.bin
    printf -- '\001\001\377\001\277\001\002\003\004\005\006\007\010\011\012\013\014\015\016\017\020\021\022\023\024\025\026\027\030\031\032\033\034\035\036\037 !"#$%%&abcdefghijklmnopqrstuvwxyz' > src/fuzz/corpus_cellgrid/valid_replay_mixed.bin
    printf -- '\002\016\004\033[2;3H\033[1;31mhi\033[0m\033[1;1HZ\033[K\033]8;;https://a.example/\007x\033]8;;\007' > src/fuzz/corpus_cellgrid/valid_vt_sgr_cursor_link.bin
    printf -- '\002\007\002abcdef\344\273\245\344\273\245\033[1;7H\344\273\245\033[1;1H1\357\270\217\342\203\243' > src/fuzz/corpus_cellgrid/valid_vt_wide_wrap_keycap.bin
    printf -- '\002\004\001\342\232\241\342\200\215\342\230\272\357\270\216\342\232\241\342\200\215\360\237\221\250\342\200\215\360\237\221\251' > src/fuzz/corpus_cellgrid/hostile_vt_zwj_margin.bin
    printf -- '\002\011\005\033[2;4r\033[4;1H\n\n\n\033[2L\033[3M\033[5S\033[5T\033[?7l\033[1;9Hxy\033[?7h\033[99999999;99999999H' > src/fuzz/corpus_cellgrid/hostile_vt_scroll_region.bin
    printf -- '\002\021\006\033]8;;https://a.example/\000\033\\\033]8;id=;javascript:x\007\033[38:2::1:2m\033[48;2;300;1;1m\033[;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;m\377\300\257' > src/fuzz/corpus_cellgrid/hostile_vt_bad_sequences.bin
    printf -- '\003\007\003\011\001\002\003\004\005\006\007\010\011\012\013\014\015\016\017\020\021\022\023\024\025\026\027' > src/fuzz/corpus_cellgrid/valid_ops_mutations.bin
    printf -- '\003\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377' > src/fuzz/corpus_cellgrid/hostile_ops_max_bytes.bin
    ;;
  layout-seeds)
    rm -rf src/fuzz/corpus_layout; mkdir -p src/fuzz/corpus_layout
    printf -- '\000\005\001\003\002\000\004\007\001\000\002\005\003\001\004\002\000\006\003\001\002\004\005\000\001\002\003\004\005\006\007\010\011\012\013' > src/fuzz/corpus_layout/valid_small_tree.bin
    printf -- '\001\037\001\377\002\377\003\377\004\377\005\377\006\377\007\377\000\377\001\377\002\377\003\377\004\377\005\377\006\377\007\377' > src/fuzz/corpus_layout/hostile_big_sizes.bin
    printf -- '\001\017\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000' > src/fuzz/corpus_layout/hostile_all_zero.bin
    printf -- '\000\037\255\003\377\201\002\100\200\300\077\177\277\337\357\367\373\375\376\377\000\001\002\003\004\005\006\007\010\011\012\013\014\015\016\017' > src/fuzz/corpus_layout/valid_mixed_justify.bin
    ;;
  imagecells-seeds)
    rm -rf src/fuzz/corpus_imagecells; mkdir -p src/fuzz/corpus_imagecells
    _seed_hex src/fuzz/corpus_imagecells valid_kitty_reply.bin 08020100003001070103010101
    _seed_hex src/fuzz/corpus_imagecells hostile_kitty_reply.bin 080047693d312c693d323b4f4b
    _seed_hex src/fuzz/corpus_imagecells valid_kitty_rgba.bin 000101020105031c6d3a710f5896619a5b4cc372d1b164165c0050bccf1e2a8f27c4a468e4ef6426db23b9caef1106777f4ad3f670b244be3cb06b2abcfb8f63f9b9a56ff9706e294a806e5e6ce10480ae546b546c0cdc66fccbfdc877de10ff47
    _seed_hex src/fuzz/corpus_imagecells valid_kitty_png.bin 01020000000041c2286331167470c795aacde6e80c237f62b7e80cc2232d4eee255dcfe73540ee65b8a073b076c41f9f7cb3b7147da78bf43ab442f1fceab70cf72e1ef815bcc88ae3c41529fdcbbb8585ef51dab3c673370a441debb8cf0476
    _seed_hex src/fuzz/corpus_imagecells hostile_kitty_fields.bin 000000ff7f01ff8711337971ec5e5e99f4931f0a0e252b3f0811f16658ddd8ae53f273bfcd993c0e310c0fba82095d58a5bcd78739537b8b0cdb45b7b1c1c08713d657a1527d35813d17c0b0bf5e1fe1669d8447887e5b93979d4b2e0751a8caa1
    _seed_hex src/fuzz/corpus_imagecells valid_kitty_place.bin 02007144c0898837d8833eefca3f3c1c1a6e0463745dcfd5b28668590856a9cd2e6e771e5a0ff1805b866eea93f60fb510aa329e1f10fe630787eae9d1a08c9686fcf6f3e04724f29aaa23cdf5a08e78679f582857e4658c98e1bf88
    _seed_hex src/fuzz/corpus_imagecells hostile_kitty_delete.bin 0201a19e4f9a3ae696a0d80b94cd9128504aaabe11eb6038e28b613f2262ce6b6132a1e1e82409a0142511289a5c136fd036470153614901161d9095352d93d3bc9b790d9266dd69d1ac7be98eb22634b42b82f20bfd949e78c23f38
    _seed_hex src/fuzz/corpus_imagecells valid_kitty_animate.bin 0202184d1351720aed27a34113de42435d88e2097e7a44bf595fa8985b5f652d5c22c0229b0d3233b45468f7027e4d2e0e8e65af108d587d80563d5239cd7164175af4ef570c7dc76a63c5c07b88c5f70dc1bf8cfda8912ebf871829
    _seed_hex src/fuzz/corpus_imagecells valid_kitty_query.bin 02049a86b52a3b7d4551138dc915ed21725f90092f86d60c598737876337dacfe984b5ee534d88c1337ed4977d65817f848dca719d05c922f79193a7ec3f48fca7bb4f54b31d7288eb22fa77ccd63c9c314da1270092318003dc1f31
    _seed_hex src/fuzz/corpus_imagecells valid_placeholders.bin 03005acbf5257a4996cca0b1e25622eb4fdac2af2850559ef51dda0d33357c6ae3cdaeefb1fdfbe383ae1b15eaf4fd0a86aac175243f1a75131f69fe5880748eb1c484c4756dbde9723ced203f42e665a0ba7061009617cf7e418b71
    _seed_hex src/fuzz/corpus_imagecells valid_placeholders_big.bin 03ff416999eabf379b4e349058d76681be686c73fd0cbd68852625371396cad559947e5ba43e53cea6938d386450baf8a12d8b4efd3f16f3af2d6767ebb78ec9d08894c7e7e519102337106347348ab9d39b14b96baff5f8510d5aa9
    _seed_hex src/fuzz/corpus_imagecells valid_sixel_pipeline.bin 047366003caab36d028ac8be992cd52a1ee8ec295de30fb9e6e50efb96a46ab50e314165072e60aa7ae4fbc180d71f5ffe5b78c341e635c667ca329799d3ec3ed71c56aa59133b4b5cd2af86171273b85cede9d6482ff7dd03d1ab
    _seed_hex src/fuzz/corpus_imagecells valid_sixel_exact.bin 0500d097e16c1f7043d8d7d818a8117006b32ad38183fadb8b16a5c20248a3a2e37c902a2b7a004e98bcc32ca539b54ea2924addfbe45eb22716e15dd1a7b9cfd9c25f237287b18f94313c080c6c89c4a0fd20f1c02ad3d05f9fb6a8
    _seed_hex src/fuzz/corpus_imagecells hostile_sixel_raw.bin 0601305d45a374b6f39029549d4f8a13785bd1e7fbc53465888101e8e550a2f44a1ef76f5d94d815ea630461a148db260eaeaad135912c0b4d42b9048a4ee468fbc420b3e925e2726287f61c1ec94a4598a6f232496cbd11a5a35b80
    _seed_hex src/fuzz/corpus_imagecells valid_cells_braille.bin 0600db5a85ba69cc9eef8eb1b6fee12fc84a104dc6b1b7d04efe54aec919611e8d03fa932b5733c3fd1281c2fefe26f63a5924e5b477d9791dcefcba2ae7f5f8310a13b0c2c71fea1e3bdd0dad93fb60c89c4185e33a628d680336a0
    _seed_hex src/fuzz/corpus_imagecells valid_cells_alpha.bin 0700a47fa19ed36ffc2664fca234fe8732f36cf99a26bb4448fc8b04e04abe42302e59d36540f70bdbc3bc7d45b4de44b426a3b35117ffbfd550a4fcc184fa151d174d05bc45df9084ca7dc7cb45504e8efb82987c3a1177c73439dd
    _seed_hex src/fuzz/corpus_imagecells valid_iterm.bin 0701ca54335f734710186c36502d6882237790dff294f5dedf0f6f2a053134a8ba8d7d38a156e067286a7b34b3680a52ecfa70163944e6745789899db10b6b2f363fe4ba44e34608139e5031fb77319d179a08515a1830a9bd38d80d
    ;;
  tty-seeds)
    rm -rf src/fuzz/corpus_tty; mkdir -p src/fuzz/corpus_tty
    printf -- '\001\000\177\003\001\010\060\002\000\010' > src/fuzz/corpus_tty/valid_modes.bin
    printf -- '\001\000\001\001\002\001\000\011\001\002\000\006' > src/fuzz/corpus_tty/valid_modes_swap.bin
    printf -- '\000\020\000\002\000\001\002\000\002\002\000\003\002\000\004\002\000\005\002\000\006\014\007\000\014\020\000' > src/fuzz/corpus_tty/valid_probe_full.bin
    printf -- '\000\040\001\001\000\002\004\000\005\003\000\007\011\000\010\377\001\014\001\001\001\002\001' > src/fuzz/corpus_tty/valid_probe_states.bin
    printf -- '\000\005\015\001\000\015\002\000\014\001\001\006\007\000\014\002\001' > src/fuzz/corpus_tty/hostile_after_da1.bin
    printf -- '\001\377\377\377\377\377\377\377\377\377' > src/fuzz/corpus_tty/hostile_modes_max.bin
    printf -- '\000\000' > src/fuzz/corpus_tty/hostile_empty.bin
    ;;
  termkeys-seeds)
    rm -rf src/fuzz/corpus_termkeys; mkdir -p src/fuzz/corpus_termkeys
    printf -- '\000\001\002\000\033[<0;5;5M\033[200~hi\033[201~\033[97;5u\033OP\033\033[A\033[?62;22c\033]11;rgb:ffff/0000/8080\033\\' > src/fuzz/corpus_termkeys/valid_decode.bin
    printf -- '\000\003\004\377\033[200~a\001b\033[201~\033[97;1:3u\033[1;5A\033[27;5;97~\033]5522;type=read:status=DATA:mime=dGV4dA==;AA==\033\\' > src/fuzz/corpus_termkeys/valid_kitty_paste.bin
    printf -- '\001\005\006\000\011\014\020\025\030\035\002\007\013\021\026' > src/fuzz/corpus_termkeys/valid_tokens.bin
    printf -- '\002\007\010\001hello\033[20 world \303\251\377\342\202' > src/fuzz/corpus_termkeys/valid_paste_body.bin
    printf -- '\003\011\012\000x' > src/fuzz/corpus_termkeys/valid_roundtrip.bin
    printf -- '\000\013\014\001\033[200~\033[2\033[20\033[201\033\033[201~\033[<\033[<1;2;\033P1+r\033\\\033]5522;;;\030\033[1\032\033[[' > src/fuzz/corpus_termkeys/hostile_partial.bin
    printf -- '\000\015\016\001\033[1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1A\033[99999999999;99999999999u\033[::::::u\033]4;999;rgb:/\033\\' > src/fuzz/corpus_termkeys/hostile_params.bin
    printf -- '\000\017\020\000\377\300\257\355\240\200\364\220\200\200\342\202\033[M\033[M \377\033O\033' > src/fuzz/corpus_termkeys/hostile_utf8_x10.bin
    ;;
  ansi-seeds)
    rm -rf src/fuzz/corpus_ansi; mkdir -p src/fuzz/corpus_ansi
    printf -- '\000\017a\033[31mb\033]0;t\007c\n\td\000\177\302\205\377\300\257' > src/fuzz/corpus_ansi/valid_sanitize.bin
    printf -- '\000\011\033]8;;http://x\033\\ \001' > src/fuzz/corpus_ansi/valid_sanitize_strip.bin
    printf -- '\002\005\000\003\000' > src/fuzz/corpus_ansi/valid_cursor.bin
    printf -- '\003\377\177\001\100\100\100' > src/fuzz/corpus_ansi/valid_scroll.bin
    printf -- '\004\121\004\001\001\004\050' > src/fuzz/corpus_ansi/valid_mode.bin
    printf -- '\005\377\003\001\377\000\000\002\001\002\003\002\004\005\006\007\000\011' > src/fuzz/corpus_ansi/valid_sgr.bin
    printf -- '\026\025https://example.com/ax1.y-z' > src/fuzz/corpus_ansi/valid_link.bin
    printf -- '\006\015javascript:xx' > src/fuzz/corpus_ansi/hostile_link_scheme.bin
    printf -- '\006\025https://example.com/a;;;;' > src/fuzz/corpus_ansi/hostile_link_id.bin
    printf -- '\007hello \342\234\223' > src/fuzz/corpus_ansi/valid_notify9.bin
    printf -- '\007123;4' > src/fuzz/corpus_ansi/hostile_notify9_digits.bin
    printf -- '\010title\000body \303\251' > src/fuzz/corpus_ansi/valid_notify777.bin
    printf -- '\011\003\001aid=1;cl=line' > src/fuzz/corpus_ansi/valid_mark.bin
    printf -- '\012/home/user/my dir/\303\251' > src/fuzz/corpus_ansi/valid_cwd.bin
    printf -- '\013\001cabcdefgh\000\377' > src/fuzz/corpus_ansi/valid_clip.bin
    printf -- '\014\377\000\200' > src/fuzz/corpus_ansi/valid_color.bin
    ;;
  smppk-seeds)
    rm -rf src/fuzz/corpus_smppk; mkdir -p src/fuzz/corpus_smppk
    printf -- '\000\000\000\000\000\057\000\000\000\002\000\000\000\000\000\000\000\001SMPP3TEST\000secret08\000SUBMIT1\000\120\001\001\000' > src/fuzz/corpus_smppk/valid_bind_tx.bin
    printf -- '\001\003\000\000\000\045\000\000\000\004\000\000\000\000\000\000\000\007\000\001\001S\000\001\001\061\000\000\000\000\000\000\000\000\000\002hi' > src/fuzz/corpus_smppk/valid_submit.bin
    printf -- '\000\005\000\000\000\066\000\000\000\005\000\000\000\000\000\000\003\350\000\001\001A\000\001\001B\000\004\000\000\000\000\000\000\000\000\023id:abc stat:DELIVRD' > src/fuzz/corpus_smppk/valid_deliver_receipt.bin
    printf -- '\000\000\000\000\000\010\000\000\000\004\000\000\000\000\000\000\000\001' > src/fuzz/corpus_smppk/hostile_len_short.bin
    printf -- '\000\000\177\377\377\377\000\000\000\004\000\000\000\000\000\000\000\001' > src/fuzz/corpus_smppk/hostile_len_huge.bin
    printf -- '\000\001\000\000\000\030\200\000\000\004\000\000\000\000\000\000\000\005m1\000\004\050\000\001\062' > src/fuzz/corpus_smppk/valid_resp_tlv.bin
    printf -- '\001\007\000\000\000\057\000\000\000\002\000\000\000\000\000\000\000\001SMPP3TEST\000secret08\000SUBMIT1\000\120\001\001\000\000\000\000\020\000\000\000\025\000\000\000\000\000\000\000\002' > src/fuzz/corpus_smppk/valid_two_pdus.bin
    printf -- '\002\003hello \342\202\254 world {[~]}' > src/fuzz/corpus_smppk/text_gsm.bin
    printf -- '\002\000\344\275\240\345\245\275 \360\237\230\200' > src/fuzz/corpus_smppk/text_ucs2.bin
    printf -- '\002\005ab\355\240\200cd' > src/fuzz/corpus_smppk/hostile_utf8.bin
    { printf -- '\003\000'; i=0; while [ $i -lt 152 ]; do printf a; i=$((i+1)); done; printf -- '\033e'; i=0; while [ $i -lt 20 ]; do printf b; i=$((i+1)); done; } > src/fuzz/corpus_smppk/split_gsm_escape.bin
    printf -- '\004\003\000\001\002\003\004\005\006\007\010\011\012\013' > src/fuzz/corpus_smppk/window_ops.bin
    printf -- '\005\002\000\001\002\003\004\005\006\007\010\011\012\013\014\015\016\017' > src/fuzz/corpus_smppk/reasm_ops.bin
    printf -- '\006\000id:abc sub:001 dlvrd:001 submit date:2601011200 done date:2601011201 stat:DELIVRD err:000 text:hi' > src/fuzz/corpus_smppk/dlr_text.bin
    printf -- '\007\000\005\000\003\052\003\001abc' > src/fuzz/corpus_smppk/udh_concat.bin
    printf -- '\007\000\006\010\004\000\052\002\001abc' > src/fuzz/corpus_smppk/udh_wide.bin ;;
  fstk-seeds)
    rm -rf src/fuzz/corpus_fstk; mkdir -p src/fuzz/corpus_fstk
    _seed_hex src/fuzz/corpus_fstk valid_image.bin 100363617444594e414653543105000000000000000b000000050000002c0000000000000093427dde000000004001017411410002010672741102e10f671001ef14a9100101c31001f401a91001010405130e016364c31103
    _seed_hex src/fuzz/corpus_fstk valid_image_trans.bin 540363746144594e414653543105000000000000000b000000050000002c0000000000000093427dde000000004001017411410002010672741102e10f671001ef14a9100101c31001f401a91001010405130e016364c31103
    _seed_hex src/fuzz/corpus_fstk hostile_cut.bin 100363617444594e414653543105000000000000000b000000050000002c0000000000000093427dde000000004001017411410002010672741102e10f671001ef
    _seed_hex src/fuzz/corpus_fstk hostile_delta.bin 14016144594e414653543101000000000000000200000001000000050000000000000000000000000000004009611001
    printf -- "\011\045\002ab\007\001a\001\002ab\002\002cd\003\003efg\004\004ehgf\005\000\011" > src/fuzz/corpus_fstk/valid_model_unicode.bin
    printf -- "\021\044\003cat\000\003car\001\004cart\002\003cat\003\003dog\004\002\000\377\376" > src/fuzz/corpus_fstk/valid_model_bytes.bin
    printf -- "\201\003\001b\000\001c\001\001a\002\001c\003\002cd\377\000\004" > src/fuzz/corpus_fstk/valid_unsorted.bin
    ;;
  ftsk-seeds)
    rm -rf src/fuzz/corpus_ftsk; mkdir -p src/fuzz/corpus_ftsk
    _seed_hex src/fuzz/corpus_ftsk hostile_raw_hdr.bin 0044594e414654533101000000000000000100000001000000010000000000000030000000000000000000000000000000
    _seed_hex src/fuzz/corpus_ftsk hostile_crc_fix.bin 0144594e414654533101000000000000000100000000000000000000000000000030000000000000000000000000000000
    _seed_hex src/fuzz/corpus_ftsk valid_diff_ops.bin 02000202000102030002020102030404070100010500050006070201020401070500030500070602040300070700010300
    _seed_hex src/fuzz/corpus_ftsk valid_diff_multi.bin 0301030300020406080a0102030103050709040102020001020304050107000001020007030002050007040103050106070100020500
    ;;
  kv_sst-seeds)
    rm -rf src/fuzz/corpus_kv_sst; mkdir -p src/fuzz/corpus_kv_sst
    img=000102010a6176760101020109627676000300000861626300000000100000000200000000151f49ab000302010761626476760001020106627676000000000100000000ee6e883440000000060000000700000000000000b0409430db3c4d8a00f4a363520361626308240162061a005990bddb4800000000000000180000000a00000005000000000000000a0000000000000002000000e0987efd44594b5653535401
    _seed_hex src/fuzz/corpus_kv_sst valid_table.bin 00816100$img
    _seed_hex src/fuzz/corpus_kv_sst hostile_flip.bin 00816100${img:0:20}ff${img:22}
    _seed_hex src/fuzz/corpus_kv_sst hostile_cut.bin 00816100${img:0:200}
    _seed_hex src/fuzz/corpus_kv_sst valid_ops.bin 01040209010203000920020405001141030102034a07
    _seed_hex src/fuzz/corpus_kv_sst valid_reseal.bin 02080105010203000920020405001141030102034a07
    _seed_hex src/fuzz/corpus_kv_sst hostile_reseal.bin 02080105010203000920020405001141010203000920000000ff0100040080000000
    _seed_hex src/fuzz/corpus_kv_sst valid_block.bin 0301020061000100010161010101000102620000000001000000
    _seed_hex src/fuzz/corpus_kv_sst hostile_block_empty.bin 0300000000000000
    _seed_hex src/fuzz/corpus_kv_sst hostile_block_borrow.bin 030102006100010001016107010001017a0000000001000000 ;;
  kv_store-seeds)
    rm -rf src/fuzz/corpus_kv_store; mkdir -p src/fuzz/corpus_kv_store
    _seed_hex src/fuzz/corpus_kv_store valid_edits.bin 00000009000000090100000506090000000901010209010201000708090004000900
    _seed_hex src/fuzz/corpus_kv_store hostile_edits.bin 00014001020304050607080200030504090001020901
    _seed_hex src/fuzz/corpus_kv_store valid_raw.bin 01010900000000006c0100000000000000010900000000006c02000000000000000009006c0100000000000000
    _seed_hex src/fuzz/corpus_kv_store hostile_raw.bin 01010900ffffff7f6c0100000000000000
    _seed_hex src/fuzz/corpus_kv_store valid_raw_table.bin 01010900000000006c0100000000000000010900000000006c02000000000000000109001f000000740100000000000000000100000000000000640000000000000005000000000000000100010061620009006c0100000000000000
    _seed_hex src/fuzz/corpus_kv_store valid_compact.bin 024000000301020304000005000103c50801050601060507000205
    _seed_hex src/fuzz/corpus_kv_store valid_store.bin 020500010102030401c505060006050106020701
    _seed_hex src/fuzz/corpus_kv_store hostile_store.bin 023c000307070707000001c3040005000603
    _seed_hex src/fuzz/corpus_kv_store valid_cache.bin 030300000a0001050500000607000001010a060100
    _seed_hex src/fuzz/corpus_kv_store hostile_cache.bin 030100007f00007f00047f06000701000010 ;;
  kv_wal-seeds)
    rm -rf src/fuzz/corpus_kv_wal; mkdir -p src/fuzz/corpus_kv_wal
    img=44594b5657414c018877665544332211c03ea04d00000000fac78a44130000000100000000000000180000000000000098c0601c020000000101000100000061310003006100622b68346a13000000030000000000000047000000000000004f9eb10701000000010300050000006b657976616c7565ec6ba1d4000000000400000000000000760000000000000000000000
    _seed_hex src/fuzz/corpus_kv_wal valid_log.bin 00$img
    _seed_hex src/fuzz/corpus_kv_wal valid_log_resealed.bin 04$img
    _seed_hex src/fuzz/corpus_kv_wal hostile_flip.bin 00${img:0:80}ff${img:82}
    _seed_hex src/fuzz/corpus_kv_wal hostile_cut.bin 00${img:0:150}
    printf -- '\001\001\002\003\004\005\006\007\010\001\016\000\001\000\000\000\001\001\000\002\000\000\000kvv\004\000\000' > src/fuzz/corpus_kv_wal/valid_frames.bin
    printf -- '\001\001\002\003\004\005\006\007\010\010\014\000\000\000\000\000\000\001\000k\001\001\000\377\002\010\000\001\000\000\000\000\001\000k' > src/fuzz/corpus_kv_wal/valid_counted_and_skew.bin
    printf -- '\001\001\002\003\004\005\006\007\010\000\012\000\011\000\000\000\001\377\377\377\377\377' > src/fuzz/corpus_kv_wal/hostile_count.bin
    printf -- '\002\000\000\000\000\000\003\004\010\002v\003\022\005\206\007\006' > src/fuzz/corpus_kv_wal/valid_ops.bin
    printf -- '\002\002\045\000\000\000\003\004\010\002\004\000\011\003' > src/fuzz/corpus_kv_wal/hostile_ops_cut.bin
    printf -- '\002\105\052\000\000\000\200\004\010\002\004\000\011\004' > src/fuzz/corpus_kv_wal/hostile_ops_flip.bin
    printf -- '\003\001\001\000\002\000\000\000kvv\000\001\000k' > src/fuzz/corpus_kv_wal/valid_oplist.bin
    printf -- '\003\001\003\000\004\000\000\000keyv' > src/fuzz/corpus_kv_wal/hostile_oplist_cut.bin ;;
  sqlk-seeds)
    rm -rf src/fuzz/corpus_sqlk; mkdir -p src/fuzz/corpus_sqlk
    _seed_hex src/fuzz/corpus_sqlk valid_select.bin 1f000302010101020300000405060000010000000100000002010203040506070809
    _seed_hex src/fuzz/corpus_sqlk valid_insert.bin 1f010100020103000000040000010203000405060708
    _seed_hex src/fuzz/corpus_sqlk valid_update.bin 1f020000010001020304010000060102030405060708
    _seed_hex src/fuzz/corpus_sqlk hostile_names.bin 1f000200000100010006000700080009000a000b000c000d000e000f0010
    _seed_hex src/fuzz/corpus_sqlk hostile_alloc.bin 00000302010001010101010101010101010101010101
    ;;
  cronk-seeds)
    rm -rf src/fuzz/corpus_cronk; mkdir -p src/fuzz/corpus_cronk
    printf -- "\000\000\000\000\000\000\000\000*/15 0-6 1,15 * 1-5" > src/fuzz/corpus_cronk/valid_utc.bin
    printf -- "\001\000\000\000\000\000\000\000EST5EDT,0/0,J365/25" > src/fuzz/corpus_cronk/valid_posix_all_year.bin
    _seed_hex src/fuzz/corpus_cronk hostile_packed_transitions.bin ffffff03016dff28ffffff7f01000000242424ff24242424242424242424242424242400000000002a2f37202a202a202a202933
    { printf -- '\003\000\000\000\001\000\002\000\010\000\000\000\002\000\000\000\000\000\001'; i=0; while [ $i -lt 30 ]; do printf -- '\022\064\001\002'; i=$((i+1)); done; } > src/fuzz/corpus_cronk/valid_built.bin
    { printf -- '\003\000\002\000\001\000\001\000\006\000\003\000\004\000\100\000\001\000\001'; i=0; while [ $i -lt 30 ]; do printf -- '\001\003\000\005'; i=$((i+1)); done; } > src/fuzz/corpus_cronk/valid_built_leap.bin
    printf -- "\000\001\000\000\000\000\000\007\060 2 L * *" > src/fuzz/corpus_cronk/valid_ext_zone.bin
    printf -- "\000\000\000\000\000\000\000\007\060 9 * JAN-MAR MON-FRI" > src/fuzz/corpus_cronk/valid_names.bin
    printf -- "\000\000\000\000\000\000\000\000\060 0 29 2 1" > src/fuzz/corpus_cronk/valid_leap.bin
    printf -- "\000\000\000\000\000\000\000\000*/7 * * * * *" > src/fuzz/corpus_cronk/valid_seconds.bin
    printf -- "\000\000\000\000\000\000\000\000\060 60 99999 * * *\000\377" > src/fuzz/corpus_cronk/hostile_expr.bin
    printf -- "\001\000\000\000\000\000\000\000EST5EDT,M3.2.0,M11.1.0" > src/fuzz/corpus_cronk/valid_posix.bin
    printf -- "\001\000\000\000\000\000\000\000<-03>3<-02>,M3.5.0/-2,M10.5.0/-1" > src/fuzz/corpus_cronk/valid_posix_neg.bin
    _seed_hex src/fuzz/corpus_cronk hostile_posix_degenerate.bin 01000000657869743c2d30333e343c2d8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a323e302c302f2d322c4d31302e352e302f302c302f2d322c4d31302e352d21
    { printf "\002\000\000\000\000\000\000\000"; printf "TZif2\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000"; printf "\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\001\000\000\000\004"; printf "\000\000\106\120\000\000UTC\000"; printf "TZif2\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000"; printf "\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\001\000\000\000\004"; printf "\000\000\106\120\000\000UTC\000"; printf "\nEST5EDT,M3.2.0,M11.1.0\n"; } > src/fuzz/corpus_cronk/valid_tzif.bin
    ;;
  pop3-seeds)
    rm -rf src/fuzz/corpus_pop3; mkdir -p src/fuzz/corpus_pop3
    printf -- '\000\000+OK POP3 server ready <1896.697170952@dbc.mtview.ca.us>\015\012+OK 2 messages (320 octets)\015\012+OK 2 320\015\012+OK 2 messages (320 octets)\015\0121 120\015\0122 200\015\012.\015\012+OK 120 octets\015\012Subject: x\015\012\015\012..dot\015\012.\015\012+OK message 1 deleted\015\012' > src/fuzz/corpus_pop3/valid_rfc1939.bin
    printf -- '\001\003+OK ready\015\012+OK\015\012TOP\015\012SASL PLAIN SCRAM-SHA-256\015\012RESP-CODES\015\012PIPELINING\015\012UIDL\015\012.\015\012+OK\015\0121 whqtswO00WBw418f9t5JxYwZ\015\012.\015\012-ERR [IN-USE] locked\015\012' > src/fuzz/corpus_pop3/valid_capa_uidl.bin
    printf -- '\002\001+OK hi\015\012+ \015\012+ cj1hYmM=\015\012+OK\015\012' > src/fuzz/corpus_pop3/valid_sasl.bin
    printf -- '\003\007+OK hi\015\012+OK a\015\012x\015\012..y\015\012.\015\012+OK b\015\012line\015\012..\015\012\015\012.\015\012+OK c\015\012.\015\012+OK d\015\012z\015\012.\015\012' > src/fuzz/corpus_pop3/valid_retr_stream.bin
    printf -- '\003\007+OK hi\015\012+OK\015\012a\012.\012b\015\012.\012\015\012\012.\015\012.\015\012+OK\015\012' > src/fuzz/corpus_pop3/hostile_bare_lf.bin
    printf -- '\075\005+OK hi\015\012+OK bye\015\012+OK\015\012en English\015\012es Espa\303\261ol\015\012i-default \015\012de\015\012.\015\012+OK es ok then\015\012+OK\015\012' > src/fuzz/corpus_pop3/valid_lang.bin
    printf -- '\002\002+OK\015\012+OK\015\012+OK x\015\012+OK orphan\015\012-ERR\000y\015\012+OKAY\015\012' > src/fuzz/corpus_pop3/hostile_orphan.bin
    ;;
  st-seeds)
    rm -rf src/fuzz/corpus_st; mkdir -p src/fuzz/corpus_st
    _stseed(){ local n; n=$(printf %s "$2" | wc -c | tr -d ' '); { printf "\\$(printf %03o "$1")"; printf "\\$(printf %03o "$n")\\000\\000\\000\\000\\000\\000\\000"; printf '%s' "$2"; head -c "$4" /dev/zero; } > "src/fuzz/corpus_st/$3.bin"; }
    _stseed 0 '{}' valid_empty 0
    _stseed 0 '{"t":{"dtype":"F32","shape":[1],"data_offsets":[0,4]}}' valid_one_f32 4
    _stseed 0 '{"__metadata__":{"k":"v"},"a":{"dtype":"U8","shape":[2],"data_offsets":[0,2]},"b":{"dtype":"I64","shape":[],"data_offsets":[2,10]}}' valid_meta_two 10
    _stseed 1 '{"t":{"dtype":"BF16","shape":[2,2],"data_offsets":[0,8]}}' wrap_bf16 0
    _stseed 2 'structured generator seed 0123456789abcdef' structured_a 0
    _stseed 3 'structured generator with one flipped bit' structured_flip 0
    _stseed 0 '{"a":{"dtype":"U8","shape":[1],"data_offsets":[0,1]},"a":{"dtype":"U8","shape":[1],"data_offsets":[1,2]}}' hostile_duplicate 2
    _stseed 0 '{"t":{"dtype":"F32","shape":[4294967296,4294967296,4294967296],"data_offsets":[0,0]}}' hostile_shape_overflow 0
    _stseed 0 '{"t":{"dtype":"F32","shape":[9223372036854775808],"data_offsets":[0,0]}}' hostile_dim_2p63 0
    _stseed 0 '{"a\u0000":{"dtype":"U8","shape":[1],"data_offsets":[0,1]}}' hostile_nul_name 1
    _stseed 0 '{"\ud800":{"dtype":"U8","shape":[1],"data_offsets":[0,1]}}' hostile_lone_surrogate 1
    _stseed 0 '{"a":{"dtype":"U8","shape":[2],"data_offsets":[0,2]},"b":{"dtype":"U8","shape":[2],"data_offsets":[1,3]}}' hostile_overlap 3
    _stseed 0 '{"a":{"dtype":"U8","shape":[2],"data_offsets":[0,2]},"b":{"dtype":"U8","shape":[2],"data_offsets":[3,5]}}' hostile_hole 5
    _stseed 0 '{"t":{"dtype":"F32","shape":[1,1,1,1,1,1,1,1,1],"data_offsets":[0,4]}}' hostile_rank9 4
    _stseed 0 '{"t":{"dtype":"F32","shape":[01],"data_offsets":[0,4]}}' hostile_leading_zero 4
    ;;
  tensork-seeds)
    rm -rf src/fuzz/corpus_tensork; mkdir -p src/fuzz/corpus_tensork
    printf -- '\000\001\002\000\005\007\011\000\000\000\003\003abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ' > src/fuzz/corpus_tensork/valid_gemm_small.bin
    printf -- '\000\002\001\010\037\027\011\000\001\000\002\002abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ' > src/fuzz/corpus_tensork/valid_gemm_bigk.bin
    printf -- '\000\001\037\002\005\005\005\000\000\000\003\003\200\201\200\201abc\200\201def' > src/fuzz/corpus_tensork/hostile_gemm_nonfinite.bin
    printf -- '\000\001\000\060\011\013\015\000\000\000\003\004threads and reverse runner 0123456789' > src/fuzz/corpus_tensork/valid_gemm_runner.bin
    printf -- '\001\001\000\003\005\002abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ' > src/fuzz/corpus_tensork/valid_gemmq_q8.bin
    printf -- '\001\001\001\004\011\003abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ' > src/fuzz/corpus_tensork/valid_gemmq_q4.bin
    printf -- '\002\100\000\003\005\200\200\200\200\200\200\200\200\200\200\200\200' > src/fuzz/corpus_tensork/hostile_dots_neg128.bin
    printf -- '\000\001\176\156\001\164\003' > src/fuzz/corpus_tensork/hostile_gemm_misaligned_small_m.bin
    printf -- '\003\040\001\000\200\177\000\374\000\000\200\177\377\377\177\177\000\000\004\074\001\000abcdefghijklmnop' > src/fuzz/corpus_tensork/hostile_conv_f16_edges.bin
    ;;
  bert-seeds)
    rm -rf src/fuzz/corpus_bert; mkdir -p src/fuzz/corpus_bert
    printf -- '\001\001\003\007\014\005\002\000\002\000\000abc\010tiny classifier ids 0123456789' > src/fuzz/corpus_bert/valid_two_layers.bin
    printf -- '\000\001\001\003\007\004\000\001\002\200\200def\006two chunks 0123456789' > src/fuzz/corpus_bert/valid_two_chunks.bin
    printf -- '\002\003\003\011\025\007\001\002\003\157\020ghi\014padded types runner stop 0123456789' > src/fuzz/corpus_bert/valid_half_runner_stop.bin
    printf -- '\001\000\007\005\011\027\000\377\001\013\004jkl\011labels sixty four 0123456789' > src/fuzz/corpus_bert/valid_labels64.bin
    printf -- '\000\002\002\002\002\003\001\000\002\020\007mno\004bad id 0123456789' > src/fuzz/corpus_bert/hostile_bad_id.bin
    printf -- '\000\000\000\000\000\000\000\000\000\010\000\000\000\000\000\000\000\000\000' > src/fuzz/corpus_bert/hostile_minimal.bin
    ;;
  meshk-seeds)
    rm -rf src/fuzz/corpus_mesh_wire src/fuzz/corpus_mesh_acl src/fuzz/corpus_mesh_coord src/fuzz/corpus_mesh_noise
    rm -rf src/fuzz/corpus_mesh_names; mkdir -p src/fuzz/corpus_mesh_names
    printf -- '\000\001\003\000\001\002\002\001\003\000\001\002\003\001\000\005\004ab_c' > src/fuzz/corpus_mesh_names/valid_set_ask.bin
    printf -- '\004\100\014\022\064\001\000\000\001\000\000\000\000\000\000' > src/fuzz/corpus_mesh_names/hostile_query.bin
    mkdir -p src/fuzz/corpus_mesh_wire src/fuzz/corpus_mesh_acl src/fuzz/corpus_mesh_coord src/fuzz/corpus_mesh_noise
    printf -- '\012\000\000\000\000\000\000\000\001' > src/fuzz/corpus_mesh_wire/valid_ping.bin
    printf -- '\014' > src/fuzz/corpus_mesh_wire/valid_keepalive.bin
    printf -- '\003\000\001\004gone' > src/fuzz/corpus_mesh_wire/valid_error.bin
    printf -- '\004\001\004\000\120\177\000\000\001' > src/fuzz/corpus_mesh_wire/valid_endpoints.bin
    printf -- '\005\003\000\000\000\000\000\000\000\007\000\000\000\000' > src/fuzz/corpus_mesh_wire/valid_netmap_empty.bin
    printf -- '\005\002\000\000\000\000\000\000\000\007\000\000\000\001\000\000\000\005' > src/fuzz/corpus_mesh_wire/valid_netmap_removed.bin
    printf -- '\101\000\000\000\007hello' > src/fuzz/corpus_mesh_wire/valid_relay_recv.bin
    printf -- '\102\000\000\000\007hello' > src/fuzz/corpus_mesh_wire/hostile_gone_with_data.bin
    printf -- '\005\377\377\377\377\377\377\377\377\377\377\377\377\377' > src/fuzz/corpus_mesh_wire/hostile_netmap_flags.bin
    printf -- '\360\000\001\000\000\000\000\000\000\000\000\000' > src/fuzz/corpus_mesh_wire/valid_filter_blob.bin
    printf -- '\011\004\002\001\001\003\000\002\001\000\005\002' > src/fuzz/corpus_mesh_acl/valid_rules.bin
    printf -- '\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377' > src/fuzz/corpus_mesh_acl/hostile_ff.bin
    printf -- '\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000' > src/fuzz/corpus_mesh_acl/hostile_zero.bin
    # these decoders need more bytes than libFuzzer's default limit, so the seeds carry the length
    _zeros_after(){ { printf -- "$2"; head -c "$3" /dev/zero; } > "src/fuzz/corpus_mesh_wire/$1.bin"; }
    _zeros_after valid_register '\001' 5295
    _zeros_after valid_key '\016\000\000\000\007' 3136
    _zeros_after valid_rotate_hs1 '\010\001' 3570
    _zeros_after valid_rotate_hs2 '\010\002' 2256
    _zeros_after valid_rotate_proof '\010\003' 5277
    printf -- '\015\000\000\000\007' > src/fuzz/corpus_mesh_wire/valid_keyreq.bin
    _zeros_after valid_signal_max '\007\000\000\000\007' 5725
    _zeros_after hostile_signal_over '\007\000\000\000\007' 5726
    printf -- '\000\000\000' > src/fuzz/corpus_mesh_noise/valid_msg1.bin
    printf -- '\001\000\000' > src/fuzz/corpus_mesh_noise/valid_msg2.bin
    printf -- '\002\000\000' > src/fuzz/corpus_mesh_noise/valid_box.bin
    printf -- '\000\000\000\004\101\001' > src/fuzz/corpus_mesh_noise/hostile_msg1_flip.bin
    printf -- '\002\000\060' > src/fuzz/corpus_mesh_noise/hostile_box_48.bin
    printf -- '\000\377\011' > src/fuzz/corpus_mesh_noise/hostile_msg1_longer.bin
    printf -- '\000\000\000\000\001\001' > src/fuzz/corpus_mesh_noise/hostile_msg1_version.bin
    { printf -- '\003\000\002'; head -c 3568 /dev/zero; } > src/fuzz/corpus_mesh_noise/hostile_msg1_zeros.bin
    { printf -- '\005'; head -c 4469 /dev/zero; } > src/fuzz/corpus_mesh_noise/hostile_box_zeros.bin
    { printf -- '\005\003\000\000\000\000\000\000\000\007\000\001\000\000\000\000\000\001\000'; head -c 32 /dev/zero; printf 'FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF'; head -c 20 /dev/zero; printf -- '\001a\000\000\000'; } > src/fuzz/corpus_mesh_wire/valid_netmap_peer.bin
    printf -- '\000\001\007\010\001\001\010\001\000\002\010\002\000\001\010\000\000\003\010\001\011' > src/fuzz/corpus_mesh_coord/valid_ops.bin
    printf -- '\000\000\001\001\001\001\001\001\003\003\003\003\006\006\006\007\007\010\010\010' > src/fuzz/corpus_mesh_coord/hostile_churn.bin
    ;;
  ftpk-seeds)
    rm -rf src/fuzz/corpus_ftpk_cmd src/fuzz/corpus_ftpk_path src/fuzz/corpus_ftpk_reply; mkdir -p src/fuzz/corpus_ftpk_cmd src/fuzz/corpus_ftpk_path src/fuzz/corpus_ftpk_reply
    printf -- '\200\000USER anonymous\015\012PASS x\015\012PORT 127,0,0,1,4,1\015\012EPSV ALL\015\012MLSD /pub\015\012' > src/fuzz/corpus_ftpk_cmd/valid_session.bin
    printf -- '\200\000|2|1080::8:800:200C:417A|5282|' > src/fuzz/corpus_ftpk_cmd/valid_eprt6.bin
    printf -- '\200\000227 Entering Passive Mode (192,168,1,2,19,137).' > src/fuzz/corpus_ftpk_cmd/valid_pasv.bin
    printf -- '\020\003\001\002\005\377\364\377\362ABOR\015\012\377\373\001\377\372\030\001\377\360NOOP\015\012' > src/fuzz/corpus_ftpk_cmd/hostile_telnet.bin
    printf -- '\005\002\003\007aaaaaaaaaaaa\015b\012c\015\000d\015\012\012' > src/fuzz/corpus_ftpk_cmd/hostile_crlf.bin
    printf -- '\200\003/pub/a/../b/./c//d' > src/fuzz/corpus_ftpk_path/valid_dots.bin
    printf -- '\200\000caf\303\251/\346\227\245\346\234\254' > src/fuzz/corpus_ftpk_path/valid_utf8.bin
    printf -- '\200\002../../../etc/passwd' > src/fuzz/corpus_ftpk_path/hostile_escape.bin
    printf -- '\010\000\300\257..\355\240\200/a\000b' > src/fuzz/corpus_ftpk_path/hostile_encoding.bin
    printf -- '\022\000''19980301004405.123' > src/fuzz/corpus_ftpk_path/valid_timeval.bin
    printf -- '\000\007230-hi\015\012 more\015\012230 ok\015\012' > src/fuzz/corpus_ftpk_reply/valid_multiline.bin
    printf -- '\000\003220x\015\012\000' > src/fuzz/corpus_ftpk_reply/hostile_reply.bin
    printf -- '\001\000type=file;size=5;modify=20200102030405;perm=r;UNIX.mode=0644; a b' > src/fuzz/corpus_ftpk_reply/valid_mlsx.bin
    printf -- '\001\000type=cdir;;= ../x' > src/fuzz/corpus_ftpk_reply/hostile_mlsx.bin
    printf -- '\002\000\077\000\001\002\003\004\005\006\007\010\244\001\001\002\003  name with spaces' > src/fuzz/corpus_ftpk_reply/valid_facts.bin
    printf -- '\003\005/a "quoted" dir' > src/fuzz/corpus_ftpk_reply/valid_pwd.bin
    printf -- '\004\011\001\007\010\000' > src/fuzz/corpus_ftpk_reply/hostile_long_lines.bin
    { printf -- '\005\000\001\244\201\000\000\001\000\000\000\007\000\000\000\000\000\000\000\000\000\000\000\000\000\000\200'; head -c 15 /dev/zero; printf -- 'UNIX\016MODE;size;'; } > src/fuzz/corpus_ftpk_reply/hostile_stat_oldest.bin
    ;;

  imap-seeds)
    mkdir -p src/fuzz/corpus_imapk src/fuzz/corpus_imap_set
    printf -- '\001\000''136,1:3,9:7,4294967294:4294967295' > src/fuzz/corpus_imap_set/valid_mixed.bin
    printf -- '\002\000''1:65536' > src/fuzz/corpus_imap_set/valid_cap_edge.bin
    printf -- '\201\000\005\001\001\002\003\000\004\010\001\175\001\001' > src/fuzz/corpus_imap_set/valid_gen.bin
    printf -- '\000\007''01,0:3,4294967296,1:*,$,1::2,' > src/fuzz/corpus_imap_set/hostile_grammar.bin
    printf -- '\017\000\001\001\001\000\000\001\001\002\000\000' > src/fuzz/corpus_imapk/valid_section_clash.bin
    printf -- '\003\000''1:4294967295' > src/fuzz/corpus_imap_set/hostile_huge.bin
    printf -- '\101\002''300:310,405;1:3;9:7;4294967295' > src/fuzz/corpus_imap_set/valid_vanished_multi.bin
    printf -- '\100\020''1:10;11:16;17;1' > src/fuzz/corpus_imap_set/hostile_vanished_cap.bin
    printf -- '\000\005* OK [CAPABILITY IMAP4rev2 LITERAL+] ready\015\012* 172 EXISTS\015\012* OK [UIDVALIDITY 3857529045] UIDs valid\015\012* FLAGS (\\Seen \\Draft)\015\012* LIST () "/" INBOX ("OLDNAME" ("inbox"))\015\012A142 OK [READ-WRITE] SELECT completed\015\012' > src/fuzz/corpus_imapk/valid_select.bin
    printf -- '\001\003* 12 FETCH (FLAGS (\\Seen) INTERNALDATE "17-Jul-1996 02:44:25 -0700" RFC822.SIZE 4286 ENVELOPE ("d" "s" (("T" NIL "g" "c")) NIL NIL ((NIL NIL "i" "c"))((NIL NIL "m" "c")("J" NIL "K" "M")) NIL NIL "<m>") BODY[HEADER] {5}\015\012ab\015\012c MODSEQ (7))\015\012' > src/fuzz/corpus_imapk/valid_fetch.bin
    printf -- '\000\011* 1 FETCH (BODYSTRUCTURE (("TEXT" "PLAIN" ("CHARSET" "US-ASCII") NIL NIL "7BIT" 1152 23)("MESSAGE" "RFC822" NIL NIL NIL "7BIT" 342 (NIL "s" NIL NIL NIL NIL NIL NIL NIL NIL) ("TEXT" "HTML" NIL NIL NIL "QP" 9 1) 12) "MIXED" ("BOUNDARY" "b") ("inline" NIL) "en" NIL))\015\012' > src/fuzz/corpus_imapk/valid_bodystructure.bin
    printf -- '\001\002* NAMESPACE (("" "/")("#mh/" "/" "X-PARAM" ("FLAG1" "FLAG2"))) NIL NIL\015\012* ESEARCH (TAG "A285") UID MIN 7 MAX 3800 ALL 1:3,5\015\012* VANISHED (EARLIER) 300:310,405\015\012* STATUS {3}\015\012a b (MESSAGES 1 UIDNEXT 2 SIZE 9)\015\012* ID NIL\015\012' > src/fuzz/corpus_imapk/valid_data.bin
    printf -- '\000\001+ go {3}\015\012a OK see {3}\015\012* X a{3}\015\012abc\015\012* X {99999999999999999999}\015\012* X ~{3}\015\012\000\001\002\015\012' > src/fuzz/corpus_imapk/hostile_literals.bin
    printf -- '\000\007* X ((((((((((((((((((((a))))))))))))))))))))\015\012* 1 FETCH (BODY[1.0.TEXT] NIL)\015\012A OK [COPYUID 1 1:3 4:5] x\015\012* X "a\\qb"\015\012* 1 EXISTS\012' > src/fuzz/corpus_imapk/hostile_grammar.bin
    printf -- '\004\000~peter/mail/&U,BTFw-/&ZeVnLIqe-&-' > src/fuzz/corpus_imapk/valid_mutf7.bin
    printf -- '\004\000&AOQ-&AOQ-&AGE-&2D0-&AOR-' > src/fuzz/corpus_imapk/hostile_mutf7.bin
    printf -- '\015\0001:3,5,7:*,4294967295,$' > src/fuzz/corpus_imapk/valid_seqset.bin
    printf -- '\026\000a"b\\\015\012c\303\244' > src/fuzz/corpus_imapk/valid_build.bin
    printf -- '\007\00017-Jul-1996 02:44:25 -0700' > src/fuzz/corpus_imapk/valid_datetime.bin
    ;;
  ds-batch-seeds)
    mkdir -p src/fuzz/corpus_ds_batch
    _seed_hex src/fuzz/corpus_ds_batch valid_deque_ops.bin 0009280004070001090200030405000506070809
    _seed_hex src/fuzz/corpus_ds_batch valid_ring_ops.bin 0110000501000207030002000403050101020304
    _seed_hex src/fuzz/corpus_ds_batch valid_list_ops.bin 02000100020103000400050106000201030004
    _seed_hex src/fuzz/corpus_ds_batch valid_heap_ops.bin 0300000500010005020200030004000500060001000100
    _seed_hex src/fuzz/corpus_ds_batch valid_mmheap_ops.bin 04000300040501000200030405000601
    _seed_hex src/fuzz/corpus_ds_batch valid_iheap_ops.bin 05010001050002060003070004080505000406
    _seed_hex src/fuzz/corpus_ds_batch valid_xarray_ops.bin 06000003010001000502ff000103040500
    _seed_hex src/fuzz/corpus_ds_batch valid_lru_ops.bin 0705030001000101010000020000040300
    _seed_hex src/fuzz/corpus_ds_batch valid_twin_deque.bin 08000010010203040506070809101112131415160101080000000800010802050101040810
    _seed_hex src/fuzz/corpus_ds_batch hostile_twin_deque_bad.bin 080000050102ff0405040006
    _seed_hex src/fuzz/corpus_ds_batch valid_twin_ring.bin 0905000c0102030405060708090a0b0c010003020102
    _seed_hex src/fuzz/corpus_ds_batch valid_twin_list.bin 0a01000801020304050607080000040102020103000302
    _seed_hex src/fuzz/corpus_ds_batch valid_twin_heap.bin 0b00000010100f0e0d0c0b0a09080706050403020101010205020006030105
    _seed_hex src/fuzz/corpus_ds_batch hostile_twin_heap_abort.bin 0b0007000a0908070605040302010103080300070700050909
    _seed_hex src/fuzz/corpus_ds_batch valid_twin_mmheap.bin 0c00000801020304050607080a0b0c0d0e0f101101010402000403
    _seed_hex src/fuzz/corpus_ds_batch valid_twin_iheap.bin 0d00000401050206030704080110000308000402010201
    _seed_hex src/fuzz/corpus_ds_batch valid_twin_xarray.bin 0e000100ff04010203a00105a102a20601ff000110ff
    _seed_hex src/fuzz/corpus_ds_batch valid_twin_lru.bin 0f050f00040001000101010002000102000401000102000300
    _seed_hex src/fuzz/corpus_ds_batch valid_uf_ops.bin 10001f00050102030405060708090a01040102030405060708030201050002060107
    _seed_hex src/fuzz/corpus_ds_batch hostile_uf_decode.bin 100105020301000000000200000001030000000004000000000000000000
    _seed_hex src/fuzz/corpus_ds_batch valid_fenwick_ops.bin 11080102030405060708000301020304050607080901020102030405030a050406
    _seed_hex src/fuzz/corpus_ds_batch valid_segtree_ops.bin 1207010580817f0302008203040105060203040582000103020001030203
    ;;
  test-ds-batch-fuzz)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -Wall -Wextra -Werror -Isrc/core \
      tests/structures/test_ds_batch_fuzz.c src/core/ds/*.c -lm -o .obj/test_ds_batch_fuzz || return 1
    ./.obj/test_ds_batch_fuzz src/fuzz/corpus_ds_batch/*.bin ;;
  ds-bits-seeds)
    mkdir -p src/fuzz/corpus_ds_bits
    _seed_hex src/fuzz/corpus_ds_bits valid_roar_ops.bin 0003001000002002010001ffff01024000100000030000108813050000010000020000030100040200050501020000000ffff010100001000020605000710330108040000010000000200030000ff01000100090200000000ffff0100040000001000030000010000020000030100000100003ffff
    _seed_hex src/fuzz/corpus_ds_bits hostile_roar_oom.bin 0002000000ffff0101000020000185000200010010000101002001000003810100010282000000ffff020004830000002000050000010000020000030000040000050787078902
    _seed_hex src/fuzz/corpus_ds_bits valid_bits_ops.bin 0100000010881304000001000002000003000004010000100010020000010000020200030003010300000100000200000304030005050011000603000001ff000002075a
    _seed_hex src/fuzz/corpus_ds_bits hostile_bits_oom.bin 0180000000ffff000183010200000101ffff0385018701000501
    _seed_hex src/fuzz/corpus_ds_bits hostile_roar_bmp4097_oom.bin 0001000000011001810005000000
    ;;
  test-ds-bits-fuzz)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -Wall -Wextra -Werror -Isrc/core \
      tests/structures/test_ds_bits_fuzz.c src/core/ds/ds-bitset.c src/core/ds/ds-roaring-bitmap.c src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c \
      -lm -o .obj/test_ds_bits_fuzz || return 1
    ./.obj/test_ds_bits_fuzz src/fuzz/corpus_ds_bits/*.bin ;;
  ds-flat-seeds)
    mkdir -p src/fuzz/corpus_ds_flat
    _seed_hex src/fuzz/corpus_ds_flat valid_ops_collide.bin 0200050000000900010a00020b00030c00040d00050e00060f000710000811000912000a13000b14000c15000d16000e17000f1800101900111a00121b00131c00141d00151e00161f001720001821001922001a23001b24001c25001d260200020302060209020c020f021202150218021b03010303030503070309030b030d030f0311031303150317
    _seed_hex src/fuzz/corpus_ds_flat valid_ops_iter_compact.bin 02020200000000000101000202000303000404000505000606000707000808000909000a0a000b0b000c0c000d0d000e0e000f0f0010100011110012120013130014140015150016160017170a000b1c040004000400040004000400040004000400040004000400040004000400040004000400003c01003d01003e01003f010040010041010042010043010044010045010bfc
    _seed_hex src/fuzz/corpus_ds_flat valid_ops_batch.bin 02040500061400801481158216831784188519861a871b881c891d8a1e8b1f8c208d218e228f239024912592269327071400008000810182028303840485058606870788088009810a820b830c840d850e860f8710881180128113080a82838485868788898a8b090c00
    _seed_hex src/fuzz/corpus_ds_flat hostile_incr_overflow.bin 0200020000010307040000020901080103050101050101
    _seed_hex src/fuzz/corpus_ds_flat hostile_ops_oom.bin 0203043101c80900061e07c800c901ca02cb03cc04cd05ce06cf07d008d109d20ad30bd40cd50dd60ed70fd810d911da12db13dc14dd15de16df17e018e119e21ae31be41ce51d0dc8010e01100111011102
    _seed_hex src/fuzz/corpus_ds_flat valid_rec_u32_f64.bin 00010105000200000007000000000000000000f03f080000000000000000000040
    _seed_hex src/fuzz/corpus_ds_flat hostile_rec_dup.bin 00010101000200000007000000010000000700000002000000
    _seed_hex src/fuzz/corpus_ds_flat hostile_rec_negzero.bin 0001050000010000000000000000000080
    _seed_hex src/fuzz/corpus_ds_flat hostile_rec_count.bin 0001030300ffffff0f0102030405060708
    _seed_hex src/fuzz/corpus_ds_flat valid_rec_fixup.bin 0109020400000000000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728 ;;
  test-ds-flat-fuzz)
    _c_regression_targets ds-flat-seeds || return 1
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -Wall -Wextra -Werror -Isrc/core \
      tests/structures/test_ds_flat_fuzz.c src/core/ds/ds-flat.c src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c \
      -lm -o .obj/test_ds_flat_fuzz || return 1
    ./.obj/test_ds_flat_fuzz src/fuzz/corpus_ds_flat/*.bin ;;
  ds-sketch-seeds)
    mkdir -p src/fuzz/corpus_ds_sketch
    _seed_hex src/fuzz/corpus_ds_sketch valid_bloom_ops.bin 000002061122000005000601030708090204050607080903000020a0b030103020c0d0302010210030300011104050110000505020001000500070000070000100600010d000e021f000
    _seed_hex src/fuzz/corpus_ds_sketch valid_cms_ops.bin 01100433440005000601030708090204050607080903000020a0b030103020c0d0302010210030300011104050110000505020001000500070000070000100600010d000e021f000
    _seed_hex src/fuzz/corpus_ds_sketch valid_hll_ops.bin 020455660005000601030708090204050607080903000020a0b030103020c0d0302010210030300011104050110000505020001000500070000070000100600010d000e021f000
    _seed_hex src/fuzz/corpus_ds_sketch valid_cuckoo_ops.bin 030377880005000601030708090204050607080903000020a0b030103020c0d0302010210030300011104050110000505020001000500070000070000100600010d000e021f000
    _seed_hex src/fuzz/corpus_ds_sketch hostile_codec_oom.bin 0040000b01020101020304058402850301850300050201000005020202000501090007840385020100
    _seed_hex src/fuzz/corpus_ds_sketch hostile_cuckoo_full.bin 03009900000100020003000400050006000701080408090a0b0301000501080001050109000204010700000506
    _seed_hex src/fuzz/corpus_ds_sketch hostile_bad_marker.bin 011003000005c008000000000000000000
    _seed_hex src/fuzz/corpus_ds_sketch legacy_bloom7_ext.bin 00000107000005c32d00ffffffffc80000000700000000104894c31873a9c652a0110c22c0271a008b12650023b320e400000000000000
    _seed_hex src/fuzz/corpus_ds_sketch legacy_bloom_ext.bin 00000103000005c32d00ffffffff0001000003000000000100400820800800000120010c00043301102004000021300052000084020208
    _seed_hex src/fuzz/corpus_ds_sketch legacy_bloom_raw.bin 00000103000005c3100040000000030000000100000000000080
    _seed_hex src/fuzz/corpus_ds_sketch legacy_cms_ext.bin 011003000005c34a00ffffffff10000000030000004e00000000000000011a0009020a0102010f01070103020802010517010c030404010306030b010e011e020c010c0204010602070202010b020a01050109
    _seed_hex src/fuzz/corpus_ds_sketch legacy_cuckoo_raw.bin 0303000005c34f00080000000c000000000000000000008970e3d1a73c00001030000000000000bb6d000000000000f8ec334fb9610000ee3716d60000000000000000000000008f9a0000000000006f2a000000000000
    _seed_hex src/fuzz/corpus_ds_sketch legacy_hll_ext.bin 0200000005c31900ffffffff040000000000000005020105010200000000010000
    _seed_hex src/fuzz/corpus_ds_sketch legacy_hll_raw.bin 0200000005c3180004000000100000000102030405060708090a0b0c0d0e0f01
    ;;
  test-ds-sketch-fuzz)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -Wall -Wextra -Werror -Isrc/core \
      tests/structures/test_ds_sketch_fuzz.c src/core/ds/ds-bloom-filter.c src/core/ds/ds-cuckoo-filter.c src/core/ds/ds-count-min-sketch.c src/core/ds/ds-hyperloglog.c \
      src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c -lm -o .obj/test_ds_sketch_fuzz || return 1
    ./.obj/test_ds_sketch_fuzz src/fuzz/corpus_ds_sketch/*.bin ;;
  ds-quant-seeds)
    mkdir -p src/fuzz/corpus_ds_quant
    _seed_hex src/fuzz/corpus_ds_quant valid_td_ops.bin 00050010200100f90200fa06010a0410400111222203020a102030405060708090a0b04050607050003102001002001050a09400504
    _seed_hex src/fuzz/corpus_ds_quant valid_tk_ops.bin 0103070005010001020300030407000a0100090101000b02020005060301020304050600070201020304000704050608
    _seed_hex src/fuzz/corpus_ds_quant valid_tk_merge.bin 0204101005010601070108010901050106010401030102010101050106010701080109010a010b01
    _seed_hex src/fuzz/corpus_ds_quant hostile_td_record.bin 00030920013fffffffffff00000000000000000000000000000000000000000000000000000000000000000000000001
    _seed_hex src/fuzz/corpus_ds_quant hostile_tk_record.bin 01040707140100000002000000000000000000f03f010000004100000000000000f03f000000000000000002
    ;;
  test-ds-quant-fuzz)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -Wall -Wextra -Werror -Isrc/core \
      tests/structures/test_ds_quant_fuzz.c src/core/ds/ds-tdigest.c src/core/ds/ds-topk.c src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c \
      -lm -o .obj/test_ds_quant_fuzz || return 1
    ./.obj/test_ds_quant_fuzz src/fuzz/corpus_ds_quant/*.bin ;;
  ds-strs-seeds)
    mkdir -p src/fuzz/corpus_ds_strs
    _seed_hex src/fuzz/corpus_ds_strs valid_interner_ops.bin 0000000005000009020005030005090d040000050000060000040700060100070a5000
    _seed_hex src/fuzz/corpus_ds_strs valid_chash_ops.bin 019c000105000209000011010111030005020009040000053c000001150300050055a000
    _seed_hex src/fuzz/corpus_ds_strs valid_chash_jump.bin 018c000105000209000311000315000319000221000225000229000331000335000339000300040000020009030000
    _seed_hex src/fuzz/corpus_ds_strs hostile_interner_oom.bin 0000000f05001f09000f0d050f00040f00041f00001f11
    _seed_hex src/fuzz/corpus_ds_strs hostile_chash_oom.bin 0104000005003c09023c05043c00030f0000fc0d02fc09
    _seed_hex src/fuzz/corpus_ds_strs legacy_interner_rec.bin 0200050000000100000061000000000300000062006305000000c3a974c3a9020000007a7a
    _seed_hex src/fuzz/corpus_ds_strs legacy_chash_rec.bin 0300020000804d0000000000000002000000010000007801000000010000007903000000
    _seed_hex src/fuzz/corpus_ds_strs hostile_chash_dup.bin 03000300000002000000010000006101000000010000006101000000
    _seed_hex src/fuzz/corpus_ds_strs hostile_interner_dup.bin 02000200000001000000610100000061
    ;;
  test-ds-strs-fuzz)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -Wall -Wextra -Werror -Isrc/core \
      tests/structures/test_ds_strs_fuzz.c src/core/ds/ds-interner.c src/core/ds/ds-consistent-hash.c src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c \
      -lm -o .obj/test_ds_strs_fuzz || return 1
    ./.obj/test_ds_strs_fuzz src/fuzz/corpus_ds_strs/*.bin ;;
  ds-omap-seeds)
    mkdir -p src/fuzz/corpus_ds_omap
    _seed_hex src/fuzz/corpus_ds_omap valid_f64set_ops.bin 00000000002501004a00006f0100940000b90100de00000301002800004d0100720000970100bc0000e101000600002b01005000007501009a0000bf0100e400000901002e00005301007800009d0100c20000e701000c00003101036402040104010500016400050004000614c801000705022508180307091803070a5a00020c000d000b00960c030a7f00010f11
    _seed_hex src/fuzz/corpus_ds_omap valid_u64cell_ops.bin 05000000002501004a00006f0100940000b90100de00000301002800004d0100720000970100bc0000e101000600002b01005000007501009a0000bf0100e400000901002e00005301007800009d0100c20000e701000c00003101036402040104010500016400050004000614c801000705022508180307091803070a5a00020c000d000b00960c030a7f00010f11
    _seed_hex src/fuzz/corpus_ds_omap valid_i64f64_ops.bin 0a000000002501004a00006f0100940000b90100de00000301002800004d0100720000970100bc0000e101000600002b01005000007501009a0000bf0100e400000901002e00005301007800009d0100c20000e701000c00003101036402040104010500016400050004000614c801000705022508180307091803070a5a00020c000d000b00960c030a7f00010f11
    _seed_hex src/fuzz/corpus_ds_omap valid_decode_f64set.bin 844f01000002000000000000000000f03f0000000000000040
    _seed_hex src/fuzz/corpus_ds_omap valid_decode_fixed_header.bin c002000000000000f0bf0000000000000840
    _seed_hex src/fuzz/corpus_ds_omap hostile_decode_bomb.bin 954f010201ffffff0f010203
    _seed_hex src/fuzz/corpus_ds_omap hostile_decode_nan.bin c001000000000000f87f
    _seed_hex src/fuzz/corpus_ds_omap hostile_oom_ops.bin 050e000000000e01000b000e020016000e030021000e04002c000e050037000e060042000e07004d000e000058000e010063000e02006e000e030079000e040084000e05008f000e06009a000e0700a5000e0000b0000e0100bb000e0200c6000e0300d1000e0400dc000e0500e7000e0600f2000e0700fd000e00081800010e030b05c70e020c09
    ;;
  test-ds-omap-fuzz)
    _c_regression_targets ds-omap-seeds || return 1
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) -std=gnu17 -Wall -Wextra -Werror -Isrc/core \
      tests/structures/test_ds_omap_fuzz.c src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c \
      -lm -o .obj/test_ds_omap_fuzz || return 1
    ./.obj/test_ds_omap_fuzz src/fuzz/corpus_ds_omap/*.bin ;;
  ds-radix-seeds)
    mkdir -p src/fuzz/corpus_ds_radix
    _seed_hex src/fuzz/corpus_ds_radix valid_set_ops.bin 040000031b0000021b010048a00100c1020300031b0408c1020200021b0600000005000000
    _seed_hex src/fuzz/corpus_ds_radix valid_pod_cursor.bin 050100c0000100c0010100c1020100c2830200c0010100c301068000002403c0000800c000
    _seed_hex src/fuzz/corpus_ds_radix valid_comb_deep.bin 05079680070300809007c780011414807002008005010080050600000005000000138c800009000000
    _seed_hex src/fuzz/corpus_ds_radix valid_comb_uncounted.bin 0127b48007041e80900300be4405000000085a0000075a8101
    _seed_hex src/fuzz/corpus_ds_radix valid_ref_values.bin 06000003110000c402010005400800031105000000060000000200c4020000c482
    _seed_hex src/fuzz/corpus_ds_radix hostile_oom_put.bin 050003c0000107c181010b8040000f031b05030000050b00000603000006070000090300000113c203
    _seed_hex src/fuzz/corpus_ds_radix hostile_oom_codec.bin 04073c8001060f000006130000060c000005130000051f0000
    _seed_hex src/fuzz/corpus_ds_radix valid_raw_record.bin 03030000000000000008000000610c0000006160
    _seed_hex src/fuzz/corpus_ds_radix valid_raw_values.bin 070100000008000000620102030405060708
    _seed_hex src/fuzz/corpus_ds_radix hostile_raw_unsorted.bin 030200000008000000620800000061
    _seed_hex src/fuzz/corpus_ds_radix hostile_raw_padding.bin 030100000004000000a1
    ;;
  test-ds-radix)
    _c_regression_targets ds-radix-seeds || return 1
    mkdir -p .obj
    local f="-ffp-contract=off -std=c17 -Wall -Wextra -Werror -Isrc/core" core="src/core/ds/ds-patricia.c src/core/ds/ds-common.c src/core/ds/ds-alloc.c src/core/ds/ds-typed.c src/core/ds/ds-xxhash.c" g
    $(reg_cc) $f -O2 -c src/core/ds/ds-patricia.c -o .obj/test_ds_radix_pt.o || return 1
    g=$(nm .obj/test_ds_radix_pt.o | awk '$2 ~ /^[bBdDcC]$/ {print $3}')
    [ -z "$g" ] || { echo "FAIL: ds-patricia keeps writable globals: $g"; return 1; }
    $(reg_cc) $f -O2 tests/structures/test_ds_radix.c $core -lm -lpthread -o .obj/test_ds_radix_o2 || return 1
    DS_RADIX_HUGE=1 ./.obj/test_ds_radix_o2 src/fuzz/corpus_ds_radix/*.bin || return 1
    $(reg_cc) $f -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(ds_san_flags) tests/structures/test_ds_radix.c $core -lm -lpthread -o .obj/test_ds_radix || return 1
    ./.obj/test_ds_radix src/fuzz/corpus_ds_radix/*.bin ;;
  textk-batch-seeds)
    mkdir -p src/fuzz/corpus_textk_batch
    _seed_hex src/fuzz/corpus_textk_batch valid_pairs.bin 00030000000305000602010206030409030b0100
    _seed_hex src/fuzz/corpus_textk_batch valid_fixed_left.bin 013300000003040001020c00
    _seed_hex src/fuzz/corpus_textk_batch valid_roberta.bin 02020000000203000101040203
    _seed_hex src/fuzz/corpus_textk_batch valid_nopost.bin 03030d00000209000b0c05020102040304
    _seed_hex src/fuzz/corpus_textk_batch hostile_no_pair_template.bin 040300000002020003010101
    _seed_hex src/fuzz/corpus_textk_batch hostile_only_second.bin 05030000000202000d0001020305060100
    _seed_hex src/fuzz/corpus_textk_batch hostile_slot_limit.bin 060300172903040001040001040001
    _seed_hex src/fuzz/corpus_textk_batch valid_split.bin 0003000000030400010502030204050606070816
    _seed_hex src/fuzz/corpus_textk_batch valid_stop.bin 0003000000030400010502030204050606070856 ;;
  sketchk-seeds)
    mkdir -p src/fuzz/corpus_sketchk
    _seed_hex src/fuzz/corpus_sketchk valid_words.bin 000001000000000054686520717569636b2c2062726f776e20666f78206a756d7073206f76657220746865206c617a7920646f672e20736e616b655f6361736520646f6e27742032303234
    _seed_hex src/fuzz/corpus_sketchk valid_chars_chunk.bin 000183050700000041622c2063642120e4b8ade69687e58886e8af8de3808220c38974c3a9
    _seed_hex src/fuzz/corpus_sketchk valid_stop.bin 00000103000200006f6e652074776f20746872656520666f757220666976652073697820736576656e206569676874206e696e652074656e
    _seed_hex src/fuzz/corpus_sketchk valid_size16.bin 00018f00000000007369787465656e20636f646520706f696e74207368696e676c6573206f7665722061206c6f6e676572206c696e65206f6620746578742c20616761696e20616e6420616761696e
    _seed_hex src/fuzz/corpus_sketchk hostile_utf8.bin 01000102000000006162fffe6364eda08065f0e4b8adc320660067efbfbd68c0afe4b8
    _seed_hex src/fuzz/corpus_sketchk hostile_compat.bin 0100000103000000efb7baefbca1efac8120e18480e185a1e186a8cc81cca3e3818be3829961e2808b62c2ad63e29da4efb88f
    _seed_hex src/fuzz/corpus_sketchk valid_counts_flush.bin 02674240ff071100616263646566676841424344454647483031323334353637ffffffffffffffff0000000000000000
    _seed_hex src/fuzz/corpus_sketchk valid_counts_small.bin 022101011f2f3f4f616263646566676841424344454647483031323334353637
    _seed_hex src/fuzz/corpus_sketchk valid_weighted.bin 03000000000000006162636465666768050000004142434445464748fbffffff303132333435363700000080
    _seed_hex src/fuzz/corpus_sketchk valid_minhash_small.bin 040f200005070102616263646566676831323334353637380102030405060708
    _seed_hex src/fuzz/corpus_sketchk valid_minhash_stream.bin 042088fcf0000103ffffffffffffffff0000000000000000c8c8c8c8c8c8c8c8
    _seed_hex src/fuzz/corpus_sketchk valid_minhash_thrash.bin 053f00ff200001050000000000000000ff10ff10ff10ff10
    _seed_hex src/fuzz/corpus_sketchk valid_minhash_max.bin 04ff0700c9000000616263646566676800ff00ff00ff00ff ;;
  textk-trunc-seeds)
    mkdir -p src/fuzz/corpus_textk_trunc
    _seed_hex src/fuzz/corpus_textk_trunc valid_tie.bin 1800010500030300000001010100
    _seed_hex src/fuzz/corpus_textk_trunc valid_longer.bin 180001050003040000000101010100
    _seed_hex src/fuzz/corpus_textk_trunc valid_room0.bin 1a000102000101000100
    _seed_hex src/fuzz/corpus_textk_trunc valid_only_first.bin 19000106000502000102030001020000
    _seed_hex src/fuzz/corpus_textk_trunc valid_pad_left.bin 100202000802000607
    _seed_hex src/fuzz/corpus_textk_trunc valid_flags.bin 0801fc00000808000102030405060708090a000102030405
    _seed_hex src/fuzz/corpus_textk_trunc hostile_below_specials.bin 18000100000202000102030000
    _seed_hex src/fuzz/corpus_textk_trunc hostile_single_second.bin 1200010300060000010203040506 ;;
  veck-persist-seeds)
    mkdir -p src/fuzz/corpus_veck_persist
    _seed_hex src/fuzz/corpus_veck_persist valid_flat.bin 0001030c99bee3082d52779cc1e60b30557a9fc4e90e33587da2c7ec11365b80a5caef14395e83a8cdf2173c6186abd0f51a3f6489aed3f81d42678cb1d6fb20456a8fb4d9fe2348
    _seed_hex src/fuzz/corpus_veck_persist valid_hnsw.bin 0101030ca4c9ee13385d82a7ccf1163b6085aacff4193e6388add2f71c41668bb0d5fa1f44698eb3d8fd22476c91b6db00254a6f94b9de03284d7297bce1062b50759abfe4092e53
    _seed_hex src/fuzz/corpus_veck_persist valid_ivfpq.bin 0201030cafd4f91e43688db2d7fc21466b90b5daff24496e93b8dd02274c7196bbe0052a4f7499bee3082d52779cc1e60b30557a9fc4e90e33587da2c7ec11365b80a5caef14395e
    _seed_hex src/fuzz/corpus_veck_persist valid_mapped_flat.bin 0002032c9ec3e80d32577ca1c6eb10355a7fa4c9ee13385d82a7ccf1163b6085aacff4193e6388add2f71c41668bb0d5fa1f44698eb3d8fd22476c91b6db00254a6f94b9de03284d
    _seed_hex src/fuzz/corpus_veck_persist valid_mapped_hnsw.bin 0102032ca9cef3183d6287acd1f61b40658aafd4f91e43688db2d7fc21466b90b5daff24496e93b8dd02274c7196bbe0052a4f7499bee3082d52779cc1e60b30557a9fc4e90e3358
    _seed_hex src/fuzz/corpus_veck_persist valid_mapped_ivfpq.bin 0202032cb4d9fe23486d92b7dc01264b7095badf04294e7398bde2072c51769bc0e50a2f54799ec3e80d32577ca1c6eb10355a7fa4c9ee13385d82a7ccf1163b6085aacff4193e63
    _seed_hex src/fuzz/corpus_veck_persist hostile_forged_flat.bin 0000031ca3c8ed12375c81a6cbf0153a5f84a9cef3183d6287acd1f61b40658aafd4f91e43688db2d7fc21466b90b5daff24496e93b8dd02274c7196bbe0052a4f7499bee3082d52
    _seed_hex src/fuzz/corpus_veck_persist hostile_forged_hnsw.bin 0100031caed3f81d42678cb1d6fb20456a8fb4d9fe23486d92b7dc01264b7095badf04294e7398bde2072c51769bc0e50a2f54799ec3e80d32577ca1c6eb10355a7fa4c9ee13385d
    _seed_hex src/fuzz/corpus_veck_persist hostile_forged_ivfpq.bin 0200031cb9de03284d7297bce1062b50759abfe4092e53789dc2e70c31567ba0c5ea0f34597ea3c8ed12375c81a6cbf0153a5f84a9cef3183d6287acd1f61b40658aafd4f91e4368
    _seed_hex src/fuzz/corpus_veck_persist hostile_forged_mapped_flat.bin 0001033ca8cdf2173c6186abd0f51a3f6489aed3f81d42678cb1d6fb20456a8fb4d9fe23486d92b7dc01264b7095badf04294e7398bde2072c51769bc0e50a2f54799ec3e80d3257
    _seed_hex src/fuzz/corpus_veck_persist hostile_forged_mapped_hnsw.bin 0101033cb3d8fd22476c91b6db00254a6f94b9de03284d7297bce1062b50759abfe4092e53789dc2e70c31567ba0c5ea0f34597ea3c8ed12375c81a6cbf0153a5f84a9cef3183d62
    _seed_hex src/fuzz/corpus_veck_persist hostile_forged_mapped_ivfpq.bin 0201033cbee3082d52779cc1e60b30557a9fc4e90e33587da2c7ec11365b80a5caef14395e83a8cdf2173c6186abd0f51a3f6489aed3f81d42678cb1d6fb20456a8fb4d9fe23486d
    _seed_hex src/fuzz/corpus_veck_persist valid_sq8.bin 0102030db8dd02274c7196bbe0052a4f7499bee3082d52779cc1e60b30557a9fc4e90e33587da2c7ec11365b80a5caef14395e83a8cdf2173c6186abd0f51a3f6489aed3f81d4267
    _seed_hex src/fuzz/corpus_veck_persist valid_binary_mapped.bin 0000032eb2d7fc21466b90b5daff24496e93b8dd02274c7196bbe0052a4f7499bee3082d52779cc1e60b30557a9fc4e90e33587da2c7ec11365b80a5caef14395e83a8cdf2173c61
    _seed_hex src/fuzz/corpus_veck_persist hostile_untrained_ivfpq.bin 0201034ccdf2173c6186abd0f51a3f6489aed3f81d42678cb1d6fb20456a8fb4d9fe23486d92b7dc01264b7095badf04294e7398bde2072c51769bc0e50a2f54799ec3e80d32577c
    _seed_hex src/fuzz/corpus_veck_persist hostile_forged_untrained_ivfpq.bin 0202035cd2f71c41668bb0d5fa1f44698eb3d8fd22476c91b6db00254a6f94b9de03284d7297bce1062b50759abfe4092e53789dc2e70c31567ba0c5ea0f34597ea3c8ed12375c81
    _seed_hex src/fuzz/corpus_veck_persist hostile_forged_dim.bin 0102031c000000000088ed2a12375c81a6cb0200030cf419cfaa3e6388add2f71c41668bb4d5ef1f062b50ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffa90000000410fd00ffffffffbf193e6388ffa2c7ec113600006310011840005b80add2f71c4123668bb00200030caacfd5f4193e6388fa375b80a5caef95badf04294e7398bde2072c51769bc0e50aadd27ef72f54799e10 ;;
  textk-hf-seeds)
    mkdir -p src/fuzz/corpus_textk_hf
    _seed_hex src/fuzz/corpus_textk_hf valid_norm_nfc.bin 00026597a061f1ac00
    _seed_hex src/fuzz/corpus_textk_hf valid_norm_hangul.bin 0003bbbcbdc0e161
    _seed_hex src/fuzz/corpus_textk_hf valid_norm_marks.bin 0000619c9d9e9fa0a1a2a3
    _seed_hex src/fuzz/corpus_textk_hf valid_wp_basic.bin 0108030201000301000504020700030101616201610401020001
    _seed_hex src/fuzz/corpus_textk_hf hostile_wp_prefix.bin 010a010301020180030300010201040507000161030102
    _seed_hex src/fuzz/corpus_textk_hf valid_uni_basic.bin 020603020002010202010004010003010002010200010601
    _seed_hex src/fuzz/corpus_textk_hf valid_uni_bytefallback.bin 020a0203070102040100050602010007050102030407
    _seed_hex src/fuzz/corpus_textk_hf valid_json_roundtrip.bin 057b2261223a5b312c322e35652d332c7b2262223a225c75303065395c75643833645c7564653030227d5d2c2263223a6e756c6c2c2264223a747275652c2265223a66616c73657d
    _seed_hex src/fuzz/corpus_textk_hf hostile_json_depth.bin 055b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d5d
    _seed_hex src/fuzz/corpus_textk_hf valid_json_bert.bin 03000007000000aabbcc61622c20636166c3a9205b434c535d2078
    _seed_hex src/fuzz/corpus_textk_hf valid_json_uni.bin 03010007000000aabbcc68656c6c6f2061cc816220efac81
    _seed_hex src/fuzz/corpus_textk_hf hostile_json_mutate.bin 0300092f00101c33c12244587a0000637c7a7ac3a9
    _seed_hex src/fuzz/corpus_textk_hf hostile_json_oom.bin 0400070a
    _seed_hex src/fuzz/corpus_textk_hf hostile_json_oom_uni.bin 04012005
    _seed_hex src/fuzz/corpus_textk_hf valid_bpe_model.bin 060c01020001020301010000040102020300010305020100010203040100020503010400
    _seed_hex src/fuzz/corpus_textk_hf valid_bpe_model_prefix.bin 060101020001020301010000040102020300010305020100010203040100020503010400
    _seed_hex src/fuzz/corpus_textk_hf valid_chunks_bytelevel.bin 0701000000030602030100030309030e02030d05030b0003
    _seed_hex src/fuzz/corpus_textk_hf valid_chunks_norm.bin 07030105030003090300030d0301030c03020304
    _seed_hex src/fuzz/corpus_textk_hf valid_chunks_split.bin 070401070308030003080307020303010304
    _seed_hex src/fuzz/corpus_textk_hf valid_charsmap.bin 08040100000004000000000000000000800000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000041090100780079004142c3a9
    _seed_hex src/fuzz/corpus_textk_hf hostile_charsmap_short.bin 0804000000ffffffff
    _seed_hex src/fuzz/corpus_textk_hf valid_json_bpe.bin 03020100000102030405060708090a0b61622063
    _seed_hex src/fuzz/corpus_textk_hf valid_json_bpe_fallback.bin 03060400000301020704090502080c21616220c3a9 ;;
  textk-seeds)
    mkdir -p src/fuzz/corpus_textk
    _seed_hex src/fuzz/corpus_textk valid_cl100k_text.bin 000520616263645768656c6c6f20776f726c6420200a0a2020616220646f6e2774203132333435
    _seed_hex src/fuzz/corpus_textk valid_o200k_cache.bin 0311407778797a2148656c6c6f576f726c64202048656c6c6f576f726c642061622061622061620a
    _seed_hex src/fuzz/corpus_textk valid_specials_allow.bin 090730616263642161623c7c657c3e6162203c7c657c3e206162
    _seed_hex src/fuzz/corpus_textk hostile_specials_deny.bin 190730616263642161623c7c657c3e6162203c7c657c3e206162
    _seed_hex src/fuzz/corpus_textk valid_long_run.bin 0400ff7172737421616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161616161
    _seed_hex src/fuzz/corpus_textk valid_utf8_mixed.bin 0225607576777821636166c3a920e4b8ade6968720f09f9880cc8120c2a0e280a8
    _seed_hex src/fuzz/corpus_textk hostile_oom_parse.bin 4a03056d6e6f702161622061622061622061622061626162
    _seed_hex src/fuzz/corpus_textk hostile_raw_vocab.bin 8051513d3d20300a51673d3d20310a006162
    _seed_hex src/fuzz/corpus_textk hostile_raw_vocab_oom.bin a541413d3d20300a41513d3d20310a41673d3d20320a006162
    ;;
  svc-seeds)
    mkdir -p src/fuzz/corpus_ai src/fuzz/corpus_log src/fuzz/corpus_otp
    printf -- '\000\007\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\163\164\141\162\164\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\137\163\164\141\162\164\042\054\042\155\145\163\163\141\147\145\042\072\173\042\151\144\042\072\042\155\042\054\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\042\054\042\162\157\154\145\042\072\042\141\163\163\151\163\164\141\156\164\042\054\042\143\157\156\164\145\156\164\042\072\133\135\054\042\155\157\144\145\154\042\072\042\170\042\054\042\163\164\157\160\137\162\145\141\163\157\156\042\072\156\165\154\154\054\042\163\164\157\160\137\163\145\161\165\145\156\143\145\042\072\156\165\154\154\054\042\165\163\141\147\145\042\072\173\042\151\156\160\165\164\137\164\157\153\145\156\163\042\072\061\054\042\157\165\164\160\165\164\137\164\157\153\145\156\163\042\072\061\175\175\175\012\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\042\054\042\151\156\144\145\170\042\072\060\054\042\143\157\156\164\145\156\164' > src/fuzz/corpus_ai/hostile_cut.bin
    printf -- '\000\001\145\166\145\156\164\072\040\145\162\162\157\162\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\145\162\162\157\162\042\054\042\145\162\162\157\162\042\072\173\042\164\171\160\145\042\072\042\157\166\145\162\154\157\141\144\145\144\137\145\162\162\157\162\042\054\042\155\145\163\163\141\147\145\042\072\042\157\134\165\060\060\060\060\042\175\175\012\012' > src/fuzz/corpus_ai/hostile_error_event.bin
    printf -- '\001\005\144\141\164\141\072\040\173\042\151\144\042\072\042\143\042\054\042\157\142\152\145\143\164\042\072\042\143\150\141\164\056\143\157\155\160\154\145\164\151\157\156\056\143\150\165\156\153\042\054\042\143\162\145\141\164\145\144\042\072\061\054\042\155\157\144\145\154\042\072\042\170\042\054\042\143\150\157\151\143\145\163\042\072\133\173\042\151\156\144\145\170\042\072\060\054\042\144\145\154\164\141\042\072\173\042\162\157\154\145\042\072\042\141\163\163\151\163\164\141\156\164\042\054\042\143\157\156\164\145\156\164\042\072\042\150\303\251\042\175\054\042\146\151\156\151\163\150\137\162\145\141\163\157\156\042\072\156\165\154\154\175\135\175\015\012\015\012\144\141\164\141\072\040\173\042\151\144\042\072\042\143\042\054\042\157\142\152\145\143\164\042\072\042\143\150\141\164\056\143\157\155\160\154\145\164\151\157\156\056\143\150\165\156\153\042\054\042\143\162\145\141\164\145\144\042\072\061\054\042\155\157\144\145\154\042\072\042\170\042\054\042\143\150\157\151\143\145\163\042\072\133\173\042\151\156\144\145\170\042\072\060\054\042\144\145\154\164\141\042\072\173\042\164\157\157\154\137\143\141\154\154\163\042\072\133\173\042\151\156\144\145\170\042\072\060\054\042\151\144\042\072\042\164\042\054\042\164\171\160\145\042\072\042\146\165\156\143\164\151\157\156\042\054\042\146\165\156\143\164\151\157\156\042\072\173\042\156\141\155\145\042\072\042\156\042\054\042\141\162\147\165\155\145\156\164\163\042\072\042\173\042\175\175\135\175\054\042\146\151\156\151\163\150\137\162\145\141\163\157\156\042\072\156\165\154\154\175\135\175\015\012\015\012\144\141\164\141\072\040\173\042\151\144\042\072\042\143\042\054\042\157\142\152\145\143\164\042\072\042\143\150\141\164\056\143\157\155\160\154\145\164\151\157\156\056\143\150\165\156\153\042\054\042\143\162\145\141\164\145\144\042\072\061\054\042\155\157\144\145\154\042\072\042\170\042\054\042\143\150\157\151\143\145\163\042\072\133\173\042\151\156\144\145\170\042\072\060\054\042\144\145\154\164\141\042\072\173\042\164\157\157\154\137\143\141\154\154\163\042\072\133\173\042\151\156\144\145\170\042\072\060\054\042\146\165\156\143\164\151\157\156\042\072\173\042\141\162\147\165\155\145\156\164\163\042\072\042\175\042\175\175\135\175\054\042\146\151\156\151\163\150\137\162\145\141\163\157\156\042\072\042\164\157\157\154\137\143\141\154\154\163\042\175\135\175\015\012\015\012\144\141\164\141\072\040\133\104\117\116\105\135\015\012\015\012' > src/fuzz/corpus_ai/valid_chat.bin
    printf -- '\000\003\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\163\164\141\162\164\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\137\163\164\141\162\164\042\054\042\155\145\163\163\141\147\145\042\072\173\042\151\144\042\072\042\155\042\054\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\042\054\042\162\157\154\145\042\072\042\141\163\163\151\163\164\141\156\164\042\054\042\143\157\156\164\145\156\164\042\072\133\135\054\042\155\157\144\145\154\042\072\042\170\042\054\042\163\164\157\160\137\162\145\141\163\157\156\042\072\156\165\154\154\054\042\163\164\157\160\137\163\145\161\165\145\156\143\145\042\072\156\165\154\154\054\042\165\163\141\147\145\042\072\173\042\151\156\160\165\164\137\164\157\153\145\156\163\042\072\061\054\042\157\165\164\160\165\164\137\164\157\153\145\156\163\042\072\061\175\175\175\012\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\042\054\042\151\156\144\145\170\042\072\060\054\042\143\157\156\164\145\156\164\137\142\154\157\143\153\042\072\173\042\164\171\160\145\042\072\042\164\145\170\164\042\054\042\164\145\170\164\042\072\042\042\175\175\012\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\144\145\154\164\141\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\144\145\154\164\141\042\054\042\151\156\144\145\170\042\072\060\054\042\144\145\154\164\141\042\072\173\042\164\171\160\145\042\072\042\164\145\170\164\137\144\145\154\164\141\042\054\042\164\145\170\164\042\072\042\150\303\251\360\237\230\200\042\175\175\012\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\157\160\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\157\160\042\054\042\151\156\144\145\170\042\072\060\175\012\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\042\054\042\151\156\144\145\170\042\072\061\054\042\143\157\156\164\145\156\164\137\142\154\157\143\153\042\072\173\042\164\171\160\145\042\072\042\164\157\157\154\137\165\163\145\042\054\042\151\144\042\072\042\164\042\054\042\156\141\155\145\042\072\042\156\042\054\042\151\156\160\165\164\042\072\173\175\175\175\012\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\144\145\154\164\141\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\144\145\154\164\141\042\054\042\151\156\144\145\170\042\072\061\054\042\144\145\154\164\141\042\072\173\042\164\171\160\145\042\072\042\151\156\160\165\164\137\152\163\157\156\137\144\145\154\164\141\042\054\042\160\141\162\164\151\141\154\137\152\163\157\156\042\072\042\173\134\042\141\134\042\072\061\175\042\175\175\012\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\157\160\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\157\160\042\054\042\151\156\144\145\170\042\072\061\175\012\012\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\144\145\154\164\141\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\137\144\145\154\164\141\042\054\042\144\145\154\164\141\042\072\173\042\163\164\157\160\137\162\145\141\163\157\156\042\072\042\145\156\144\137\164\165\162\156\042\175\054\042\165\163\141\147\145\042\072\173\042\157\165\164\160\165\164\137\164\157\153\145\156\163\042\072\062\175\175\012\012\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\163\164\157\160\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\137\163\164\157\160\042\175\012\012' > src/fuzz/corpus_ai/valid_message.bin
    printf -- '\000\000\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\163\164\141\162\164\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\137\163\164\141\162\164\042\054\042\155\145\163\163\141\147\145\042\072\173\042\151\144\042\072\042\155\042\054\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\042\054\042\162\157\154\145\042\072\042\141\163\163\151\163\164\141\156\164\042\054\042\143\157\156\164\145\156\164\042\072\133\135\054\042\155\157\144\145\154\042\072\042\170\042\054\042\163\164\157\160\137\162\145\141\163\157\156\042\072\156\165\154\154\054\042\163\164\157\160\137\163\145\161\165\145\156\143\145\042\072\156\165\154\154\054\042\165\163\141\147\145\042\072\173\042\151\156\160\165\164\137\164\157\153\145\156\163\042\072\061\054\042\157\165\164\160\165\164\137\164\157\153\145\156\163\042\072\061\175\175\175\015\012\015\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\042\054\042\151\156\144\145\170\042\072\060\054\042\143\157\156\164\145\156\164\137\142\154\157\143\153\042\072\173\042\164\171\160\145\042\072\042\164\145\170\164\042\054\042\164\145\170\164\042\072\042\042\175\175\015\012\015\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\144\145\154\164\141\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\144\145\154\164\141\042\054\042\151\156\144\145\170\042\072\060\054\042\144\145\154\164\141\042\072\173\042\164\171\160\145\042\072\042\164\145\170\164\137\144\145\154\164\141\042\054\042\164\145\170\164\042\072\042\150\303\251\360\237\230\200\042\175\175\015\012\015\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\157\160\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\157\160\042\054\042\151\156\144\145\170\042\072\060\175\015\012\015\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\141\162\164\042\054\042\151\156\144\145\170\042\072\061\054\042\143\157\156\164\145\156\164\137\142\154\157\143\153\042\072\173\042\164\171\160\145\042\072\042\164\157\157\154\137\165\163\145\042\054\042\151\144\042\072\042\164\042\054\042\156\141\155\145\042\072\042\156\042\054\042\151\156\160\165\164\042\072\173\175\175\175\015\012\015\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\144\145\154\164\141\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\144\145\154\164\141\042\054\042\151\156\144\145\170\042\072\061\054\042\144\145\154\164\141\042\072\173\042\164\171\160\145\042\072\042\151\156\160\165\164\137\152\163\157\156\137\144\145\154\164\141\042\054\042\160\141\162\164\151\141\154\137\152\163\157\156\042\072\042\173\134\042\141\134\042\072\061\175\042\175\175\015\012\015\012\145\166\145\156\164\072\040\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\157\160\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\143\157\156\164\145\156\164\137\142\154\157\143\153\137\163\164\157\160\042\054\042\151\156\144\145\170\042\072\061\175\015\012\015\012\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\144\145\154\164\141\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\137\144\145\154\164\141\042\054\042\144\145\154\164\141\042\072\173\042\163\164\157\160\137\162\145\141\163\157\156\042\072\042\145\156\144\137\164\165\162\156\042\175\054\042\165\163\141\147\145\042\072\173\042\157\165\164\160\165\164\137\164\157\153\145\156\163\042\072\062\175\175\015\012\015\012\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\163\164\157\160\015\012\144\141\164\141\072\040\173\042\164\171\160\145\042\072\042\155\145\163\163\141\147\145\137\163\164\157\160\042\175\015\012\015\012' > src/fuzz/corpus_ai/valid_message_crlf.bin
    printf -- '\000\000\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\163\164\141\162\164\015\012\144\141\164\141\072\040\173\015\012\144\141\164\141\072\040\040\042\164\171\160\145\042\072\040\042\155\145\163\163\141\147\145\137\163\164\141\162\164\042\054\015\012\144\141\164\141\072\040\040\042\155\145\163\163\141\147\145\042\072\040\173\015\012\144\141\164\141\072\040\040\040\042\151\144\042\072\040\042\155\042\054\015\012\144\141\164\141\072\040\040\040\042\164\171\160\145\042\072\040\042\155\145\163\163\141\147\145\042\054\015\012\144\141\164\141\072\040\040\040\042\162\157\154\145\042\072\040\042\141\163\163\151\163\164\141\156\164\042\054\015\012\144\141\164\141\072\040\040\040\042\143\157\156\164\145\156\164\042\072\040\133\135\054\015\012\144\141\164\141\072\040\040\040\042\155\157\144\145\154\042\072\040\042\170\042\054\015\012\144\141\164\141\072\040\040\040\042\163\164\157\160\137\162\145\141\163\157\156\042\072\040\156\165\154\154\054\015\012\144\141\164\141\072\040\040\040\042\165\163\141\147\145\042\072\040\173\015\012\144\141\164\141\072\040\040\040\040\042\151\156\160\165\164\137\164\157\153\145\156\163\042\072\040\061\054\015\012\144\141\164\141\072\040\040\040\040\042\157\165\164\160\165\164\137\164\157\153\145\156\163\042\072\040\061\015\012\144\141\164\141\072\040\040\040\175\015\012\144\141\164\141\072\040\040\175\015\012\144\141\164\141\072\040\175\015\012\015\012\145\166\145\156\164\072\040\155\145\163\163\141\147\145\137\163\164\157\160\015\012\144\141\164\141\072\040\173\015\012\144\141\164\141\072\040\040\042\164\171\160\145\042\072\040\042\155\145\163\163\141\147\145\137\163\164\157\160\042\015\012\144\141\164\141\072\040\175\015\012\015\012' > src/fuzz/corpus_ai/valid_multiline_crlf.bin
    printf -- '\012\006\141\012\142\015\000\042\143\075\173\175\342\200\250' > src/fuzz/corpus_log/hostile_newline.bin
    printf -- '\002\003\155\163\147\040\154\145\166\145\154\040\164\151\155\145' > src/fuzz/corpus_log/hostile_reserved_key.bin
    printf -- '\140\002\330\000\000\141\337\377\327\377\000\142' > src/fuzz/corpus_log/hostile_surrogate.bin
    printf -- '\110\002\330\075\336\000\334\000\000\141' > src/fuzz/corpus_log/hostile_surrogate_text.bin
    printf -- '\002\004\165\163\145\162\040\141\154\151\143\145' > src/fuzz/corpus_log/valid_fields.bin
    printf -- '\300\000\141\045\060\060\072\142\077\163\145\143\162\145\164\075\115\132\130\127\066\046\144\151\147\151\164\163\075\066\046\143\157\165\156\164\145\162\075\061\070\064\064\066\067\064\064\060\067\063\067\060\071\065\065\061\066\061\065' > src/fuzz/corpus_otp/hostile_uri.bin
    printf -- '\000\000\000\000\000\000\000\000\000\001\061\062\063\064\065\066\067\070\071\060\061\062\063\064\065\066\067\070\071\060' > src/fuzz/corpus_otp/valid_hotp.bin
    printf -- '\002\012\101\102\103\104\105\106\107\110\061\062\063\064\065\066\067\070\071\060' > src/fuzz/corpus_otp/valid_totp_sha512.bin
    printf -- '\200\000\157\164\160\141\165\164\150\072\057\057\164\157\164\160\057\105\170\072\141\154\151\143\145\045\064\060\147\056\143\157\155\077\163\145\143\162\145\164\075\112\102\123\127\131\063\104\120\105\110\120\113\063\120\130\120\046\151\163\163\165\145\162\075\105\170\046\141\154\147\157\162\151\164\150\155\075\123\110\101\062\065\066\046\144\151\147\151\164\163\075\070\046\160\145\162\151\157\144\075\066\060' > src/fuzz/corpus_otp/valid_uri.bin
    printf -- '\340\000\141\143\143\077\163\145\143\162\145\164\075\112\102\123\127\131\063\104\120\105\110\120\113\063\120\130\120\046\143\157\165\156\164\145\162\075\065' > src/fuzz/corpus_otp/valid_uri_hotp.bin
    ;;
  mail-seeds)
    mkdir -p src/fuzz/corpus_mailk src/fuzz/corpus_mailk_reply src/fuzz/corpus_mailk_sasl src/fuzz/corpus_mailk_srv src/fuzz/corpus_dkim
    printf -- '\004\000\003a\015b\012c\015\015\012.\012.\015\012' > src/fuzz/corpus_mailk/hostile_bare.bin
    printf -- '\001220 mx\015\012250-mx\015\012250 STARTTLS\015\012220 go\015\012250 injected\015\012' > src/fuzz/corpus_mailk/hostile_starttls.bin
    printf -- '\005220 mx\015\012250-mx\015\012250-AUTH PLAIN LOGIN SCRAM-SHA-256\015\012250 CHUNKING\015\012334 \015\012235 ok\015\012250 ok\015\012250 ok\015\012250 done\015\012' > src/fuzz/corpus_mailk/valid_cli_bdat.bin
    printf -- '\004220 mx\015\012250-mx\015\012250 PIPELINING\015\012250 ok\015\012250 ok\015\012354 go\015\012250 queued\015\012' > src/fuzz/corpus_mailk/valid_cli_pipe.bin
    printf -- '\204220 mx\015\012250-mx\015\012250-AUTH SCRAM-SHA-256 PLAIN\015\012250 PIPELINING\015\012334 cj1hYmMscz1RU1hDUitRNnNlazhiZjkyLGk9MTY=\015\012' > src/fuzz/corpus_mailk/valid_cli_scram.bin
    printf -- '\000\010\021hi\015\012.dot\015\012..two\015\012\015\012.\015\012after' > src/fuzz/corpus_mailk/valid_data.bin
    printf -- '\301\011HELO x\015\012MAIL FROM:<a@b>\015\012RCPT TO:<x@y>\015\012DATA\015\0120123456789012345678901234567890123456789012345\015\012.\015\012RSET\015\012' > src/fuzz/corpus_mailk_srv/hostile_over_stream.bin
    printf -- '\301\011EHLO c\015\012MAIL FROM:<a@b>\015\012RCPT TO:<x@y>\015\012BDAT 30\015\012012345678901234567890123456789BDAT 30 LAST\015\012012345678901234567890123456789MAIL FROM:<a@b>\015\012RCPT TO:<x@y>\015\012BDAT 30\015\012012345678901234567890123456789RSET\015\012' > src/fuzz/corpus_mailk_srv/hostile_over_bdat.bin
    printf -- 'OEHLO c
M<a�
MAIL FROM:<a@b> SIZE=20
RCPT TO:<x@y>
DATA
RCPT TO:<x@y>

.
' > src/fuzz/corpus_mailk_srv/hostile_split_bare_lf.bin
    printf -- '\000FROM:<a@b.example> SIZE=10 BODY=8BITMIME' > src/fuzz/corpus_mailk/valid_mail.bin
    printf -- '\002<\042q x\042@\133IPv6:2001:db8::1\135>' > src/fuzz/corpus_mailk/valid_path.bin
    printf -- '\001250-mx greets\015\012250-PIPELINING\015\012250 SIZE 100\015\012' > src/fuzz/corpus_mailk/valid_reply.bin
    printf -- '\000\001250-a\015\012251 b\015\0122500 x\015\012599 y\015\012250\015\012250-\015\012250 \015\012' > src/fuzz/corpus_mailk_reply/hostile_codes.bin
    printf -- '\002\002MAIL FROM:<@a.example,@b.example:x@c.example>\015\012RCPT TO:<x@\133300.1.1.1\135>\015\012RCPT TO:<x@-a.example>\015\012' > src/fuzz/corpus_mailk_reply/hostile_route.bin
    printf -- '\000\003550 5.1.1 <x@y> no such user\015\012452 4.5.3 too many\015\012250 2.0.0 ok\015\012' > src/fuzz/corpus_mailk_reply/valid_esc.bin
    printf -- '\001\005MAIL FROM:<a.b@c.example> SIZE=10 BODY=8BITMIME RET=HDRS ENVID=a+2Bb\015\012RCPT TO:<\042q x\042@\133IPv6:2001:db8::1\135> NOTIFY=SUCCESS,FAILURE ORCPT=rfc822;x@y\015\012' > src/fuzz/corpus_mailk_reply/valid_mail.bin
    printf -- '\000\007250-mx.example greets you\015\012250-PIPELINING\015\012250-SIZE 35882577\015\012250-AUTH PLAIN LOGIN\015\012250 ENHANCEDSTATUSCODES\015\012' > src/fuzz/corpus_mailk_reply/valid_multiline.bin
    printf -- '\001\011MAIL FROM:<\303\244@\303\274.example> SMTPUTF8\015\012RCPT TO:<Postmaster>\015\012MAIL FROM:<>\015\012' > src/fuzz/corpus_mailk_reply/valid_utf8.bin
    printf -- '\000AB==AB====' > src/fuzz/corpus_mailk_sasl/hostile_b64.bin
    printf -- '\000a=2Cb=3D=2c=3d=ZZ\302\255\342\200\213\357\254\201' > src/fuzz/corpus_mailk_sasl/hostile_names.bin
    printf -- '\000\342' > src/fuzz/corpus_mailk_sasl/hostile_saslname_bad_utf8.bin
    printf -- '\000AHRpbQB0YW5zdGFhZ3RoZQ==' > src/fuzz/corpus_mailk_sasl/valid_b64.bin
    printf -- '\000n,a=user@example.com,\001host=server.example.com\001port=587\001auth=Bearer vF9dft4qmTc2Nvb3RlckBhbHRhdmlzdGEuY29tCg==\001\001' > src/fuzz/corpus_mailk_sasl/valid_oauthbearer.bin
    printf -- '\000Ursel\000Kurt\000xipj3plmq' > src/fuzz/corpus_mailk_sasl/valid_plain.bin
    printf -- '\001n,,n=user,r=fyko+d2lbbFgONRv9qkxdawL' > src/fuzz/corpus_mailk_sasl/valid_scram_first.bin
    printf -- '\216user\000\000pencil' > src/fuzz/corpus_mailk_sasl/valid_scram_pair_wrong.bin
    printf -- 'Fus=er,x\000adm=in\000p\303\244ss word' > src/fuzz/corpus_mailk_sasl/valid_scram_pair.bin
    printf -- 'Ar=fyko+d2lbbFgONRv9qkxdawL3rfcNHYJY1ZVvWVs7j,s=QSXCR+Q6sek8bf92,i=4096' > src/fuzz/corpus_mailk_sasl/valid_scram_server.bin
    printf -- '\000user=someuser@example.com\001auth=Bearer vF9dft4qmTc2Nvb3RlckBhdHRhdmlzdGEuY29tCg==\001\001' > src/fuzz/corpus_mailk_sasl/valid_xoauth2.bin
    printf -- '\000\001HELO\015\012foo\015\012bar\015\012MAIL\015\012RCPT\015\012DATA\015\012BDAT x\015\012AUTH BOGUS\015\012\015\012' > src/fuzz/corpus_mailk_srv/hostile_errors.bin
    printf -- '\000\002EHLO aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\015\012NOOP\015\012' > src/fuzz/corpus_mailk_srv/hostile_long.bin
    printf -- 'A\011EHLO c8888888888888888888888888888888888888888888888888888888888\015\012MAIL FROM:<a@b> SIZE=20\015\012RCPT TO:\000\000\000\005<x@y>\015\012RCPT TO c8888888888888888888888888@b.eMAIL FROM:<a@b> SIZE=20\015\012RC\001\000\000\000PT TO:<x@y>\015\012RCPT TO:<z@y>-\012DATA\015\0120123AXXXXXXXXXXXXX\015\012.\015\231\231\231\231\231\231\231\231\231\231O:<z@y>-\012DATA\015\0120123AXXXXXXXXXXXXX\015\012.\015\231\231\231\231\231\231\231\231\231\231\231\231\231\231\231\231\346\346\231\231\231\346\346\346\346\346' > src/fuzz/corpus_mailk_srv/hostile_size_overread.bin
    printf -- '\023\001EHLO c\015\012AUTH PLAIN AHRpbQB4\015\012AUTH LOGIN\015\012dGlt\015\012eA==\015\012MAIL FROM:<q@b>\015\012RSET\015\012' > src/fuzz/corpus_mailk_srv/valid_auth.bin
    printf -- 'O\005EHLO c\015\012MAIL FROM:<a@b.example> BODY=BINARYMIME\015\012RCPT TO:<x@y.example>\015\012BDAT 5\015\012ab\015\012cBDAT 2 LAST\015\012zzNOOP\015\012' > src/fuzz/corpus_mailk_srv/valid_bdat.bin
    printf -- '\007\003EHLO c\015\012MAIL FROM:<a@b.example>\015\012RCPT TO:<x@y.example>\015\012RCPT TO:<no@y.example>\015\012DATA\015\012hi\015\012..x\015\012.\015\012QUIT\015\012' > src/fuzz/corpus_mailk_srv/valid_data.bin
    printf -- 'A\011EHLO c\015\012MAIL FROM:<a@b> SIZE=20\015\012RCPT TO:<x@y>\015\012RCPT TO:<z@y>\015\012DATA\015\0120123456789abcdefghijXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX\015\012.\015\012MAIL FROM:<a@b>\015\012RCPT TO:<x@y>\015\012DATA\015\012ok\015\012.\015\012' > src/fuzz/corpus_mailk_srv/valid_pipeline.bin
    printf -- '\002\011From: a\015\012\015\012 \011 \015\012\015 \012\012.\015\012  \015\012' > src/fuzz/corpus_dkim/hostile_body.bin
    printf -- '\001\003v=1; a=rsa-sha256; d=@; s=s; h=from; bh=2jUSOH9NhtVGCQWNr9BrIAPreKQjO6Sn7XIkfJVOzv8=; b=AIAA' > src/fuzz/corpus_dkim/hostile_d_at.bin
    printf -- '\003\007v=1;a=rsa-sha256;d=x;s=y;h=from;bh=2jUSOH9NhtVGCQWNr9BrIAPreKQjO6Sn7XIkfJVOzv8=;b=AA==;t=9223372036854775807;x=9223372036854775808;i=@y.x' > src/fuzz/corpus_dkim/hostile_tags.bin
    printf -- '\001\003v=1; a=ed25519-sha256; d=b\303\274cher.example; s=s; h=from; bh=2jUSOH9NhtVGCQWNr9BrIAPreKQjO6Sn7XIkfJVOzv8=; b=AIAA' > src/fuzz/corpus_dkim/valid_d_ulabel.bin
    printf -- '\002\001v=DKIM1; k=ed25519; h=sha256; s=email; t=y:s; p=11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=' > src/fuzz/corpus_dkim/valid_key_ed.bin
    printf -- '\002\001v=DKIM1; p=' > src/fuzz/corpus_dkim/valid_key_revoked.bin
    printf -- 'G\005From: a@b\015\012To: c\015\012Subject:  s \015\012\011folded\015\012\015\012body  \011 x\015\012\015\012\015\012' > src/fuzz/corpus_dkim/valid_msg.bin
    printf -- '\001\003v=1; a=rsa-sha256; d=example.com; s=sel; c=relaxed/simple; h=from:to; bh=2jUSOH9NhtVGCQWNr9BrIAPreKQjO6Sn7XIkfJVOzv8=; t=10; x=20; l=5; b=AAAA' > src/fuzz/corpus_dkim/valid_sig.bin
    printf -- '\000\002From: a\015\012DKIM-Signature: v=1; a=ed25519-sha256; c=relaxed/relaxed; d=example.com; s=s; h=from:from; bh=2jUSOH9NhtVGCQWNr9BrIAPreKQjO6Sn7XIkfJVOzv8=; b=AAAA\015\012\015\012hi\015\012' > src/fuzz/corpus_dkim/valid_signed.bin
    ;;
  ctap-seeds)
    rm -rf src/fuzz/corpus_ctap; mkdir -p src/fuzz/corpus_ctap
    _seed_hex src/fuzz/corpus_ctap valid_roundtrip.bin 001db901100500
    _seed_hex src/fuzz/corpus_ctap valid_roundtrip_small.bin 000039020703010000
    _seed_hex src/fuzz/corpus_ctap valid_packets.bin 011190000074657374741190000001000203
    _seed_hex src/fuzz/corpus_ctap hostile_packets_seq.bin 01119001008101020304050501020304050607
    _seed_hex src/fuzz/corpus_ctap valid_rdesc.bin 020000010100
    _seed_hex src/fuzz/corpus_ctap hostile_rdesc.bin 020201010001060606feff
    _seed_hex src/fuzz/corpus_ctap valid_info.bin 03a80182684649444f5f325f30684649444f5f325f3103500202020202020202020202020202020204a462726bf5627570f569636c69656e7450696ef56e70696e557641757468546f6b656ef5051908000682020107080818800d04
    _seed_hex src/fuzz/corpus_ctap valid_att.bin 03a301646e6f6e65025871a379a6f6eeafb9a55e378c118034e2751e682fab9f2d30ab13d2125586ce19474500000001a0a1a2a3a4a5a6a7a8a9aaabacadaeaf001042424242424242424242424242424242a4010103272006215820090909090909090909090909090909090909090909090909090909090909090903a0
    _seed_hex src/fuzz/corpus_ctap valid_assert.bin 03a601a2626964504242424242424242424242424242424264747970656a7075626c69632d6b6579025825a379a6f6eeafb9a55e378c118034e2751e682fab9f2d30ab13d2125586ce194705000000010358400101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010104a36269644101646e616d6561616b646973706c61794e616d656162050206f5
    _seed_hex src/fuzz/corpus_ctap valid_ec2.bin 03a50102033818200121582003030303030303030303030303030303030303030303030303030303030303032258200404040404040404040404040404040404040404040404040404040404040404
    _seed_hex src/fuzz/corpus_ctap hostile_nested.bin 03a1184081818181818181818181818181818181818181818100
    _seed_hex src/fuzz/corpus_ctap hostile_dupkey.bin 03a201800180
    _seed_hex src/fuzz/corpus_ctap valid_ceremony_make.bin 040100010000000000
    _seed_hex src/fuzz/corpus_ctap valid_ceremony_get.bin 040200030000000000
    _seed_hex src/fuzz/corpus_ctap hostile_fault_seq.bin 040205020200000000
    _seed_hex src/fuzz/corpus_ctap hostile_fault_garbage.bin 0401020102000000a0
    _seed_hex src/fuzz/corpus_ctap hostile_fault_cancel.bin 040106010300000000
    _seed_hex src/fuzz/corpus_ctap hostile_fault_crypto.bin 040209010400000000
    _seed_hex src/fuzz/corpus_ctap hostile_fault_flip.bin 04010a010300250000 ;;
  webauthn-seeds)
    rm -rf src/fuzz/corpus_webauthn; mkdir -p src/fuzz/corpus_webauthn
    rm -rf src/fuzz/corpus_wak_att; mkdir -p src/fuzz/corpus_wak_att
    _seed_hex src/fuzz/corpus_wak_att valid_android.bin 000700000505
    _seed_hex src/fuzz/corpus_wak_att valid_tpm_ec.bin 0107000000
    _seed_hex src/fuzz/corpus_wak_att valid_tpm_rsa.bin 0107000700
    _seed_hex src/fuzz/corpus_wak_att hostile_raw_statement.bin 0207a163616c6726
    _seed_hex src/fuzz/corpus_webauthn valid_cbor_map.bin 0001a201020304
    _seed_hex src/fuzz/corpus_webauthn hostile_cbor_nonshortest.bin 00001805
    _seed_hex src/fuzz/corpus_webauthn hostile_cbor_dupkey.bin 0000a201020103
    _seed_hex src/fuzz/corpus_webauthn hostile_cbor_unsorted_canon.bin 0001a203040102
    _seed_hex src/fuzz/corpus_webauthn hostile_cbor_indefinite.bin 00009fff
    _seed_hex src/fuzz/corpus_webauthn hostile_cbor_tag.bin 0000c100
    _seed_hex src/fuzz/corpus_webauthn hostile_cbor_utf8.bin 000062c328
    _seed_hex src/fuzz/corpus_webauthn valid_cbor_tree.bin 010603060202040500000000
    _seed_hex src/fuzz/corpus_webauthn valid_cbor_tree_array.bin 0107030a0b0c0d0e0f1011
    _seed_hex src/fuzz/corpus_webauthn valid_cose_es256.bin 020000010505050505051122010101
    _seed_hex src/fuzz/corpus_webauthn valid_cose_ed25519.bin 020300010505050505051122010101
    _seed_hex src/fuzz/corpus_webauthn valid_cose_rs256.bin 02040001000001050505050505112201010105050505
    _seed_hex src/fuzz/corpus_webauthn valid_cose_mldsa44.bin 020b00010505050505051122010101
    _seed_hex src/fuzz/corpus_webauthn hostile_cose_short_coordinate.bin 020000010005050505051122010101
    _seed_hex src/fuzz/corpus_webauthn hostile_cose_private_member.bin 020000010505050105051122010101
    _seed_hex src/fuzz/corpus_webauthn hostile_cose_missing_crv.bin 020000010505050505051122010100
    _seed_hex src/fuzz/corpus_webauthn hostile_cose_unknown_alg.bin 020e00010505050505051122010101
    _seed_hex src/fuzz/corpus_webauthn valid_authdata_attested.bin 03450001000000011122330500
    _seed_hex src/fuzz/corpus_webauthn valid_authdata_assertion.bin 03050000000000ff112233
    _seed_hex src/fuzz/corpus_webauthn valid_authdata_ext.bin 03810000000000011122330000
    _seed_hex src/fuzz/corpus_webauthn hostile_authdata_rfu.bin 03230500000000001122330000
    _seed_hex src/fuzz/corpus_webauthn hostile_authdata_cred_len_1024.bin 03410501000000001122330000
    _seed_hex src/fuzz/corpus_webauthn hostile_authdata_ext_truncated.bin 03810a0000000000112233
    _seed_hex src/fuzz/corpus_webauthn hostile_authdata_cred_len_0.bin 03410400000000001122330000
    _seed_hex src/fuzz/corpus_webauthn valid_client.bin 04000002000101010300010201010200060101000001010000000000
    _seed_hex src/fuzz/corpus_webauthn valid_client_cross.bin 04010002000101010300010201010200060101000001010000000000
    _seed_hex src/fuzz/corpus_webauthn hostile_client_dup_type.bin 04000002000100010300010201010200060101000001010000000000
    _seed_hex src/fuzz/corpus_webauthn hostile_client_cross_invalid.bin 04030002000101010300010201010200060101000001010000000000
    _seed_hex src/fuzz/corpus_webauthn valid_cert_es256.bin 05308201a63082014ca0030201020204050d84c7300a06082a8648ce3d0403023038310b300906035504060c02555331123010060355040a0c095465737420526f6f743115301306035504030c0c5465737420526f6f74204341301e170d3230303130313030303030305a170d3430303130313030303030305a3049310b300906035504060c025553310a3008060355040a0c015431223020060355040b0c1941757468656e74696361746f72204174746573746174696f6e310a300806035504030c014c3059301306072a8648ce3d020106082a8648ce3d0301070342000409d5beab10100da73e5c15fe04d7ee7ba236d106ef4b48143ae8e9eca2e24fc29445f3804153c91374b002fac9393e826e2c58e1ae0c1bb57423f980a5cf2ec4a3333031300c0603551d130101ff040230003021060b2b0601040182e51c01010404120410a0a1a2a3a4a5a6a7a8a9aaabacadaeaf300a06082a8648ce3d0403020348003045022074f05e9a1a40d319b52ae7903478f7f5b99051d559ac51750cb4f97bfb9b56cc022100cc4ffec7ff7a3f9461cb364b9d92f229a1f3f3427145599ca3cd4f74107be4ee
    _seed_hex src/fuzz/corpus_webauthn valid_cert_unmutated.bin 050100
    _seed_hex src/fuzz/corpus_webauthn hostile_cert_bitflips.bin 05010210334055
    _seed_hex src/fuzz/corpus_webauthn hostile_cert_truncated_mutated.bin 050201050701030205
    _seed_hex src/fuzz/corpus_webauthn hostile_cert_truncated.bin 05308201a63082014ca0030201020204050d84c7300a06082a8648ce3d0403023038310b300906035504060c02555331123010060355040a0c095465737420526f6f743115301306035504030c0c5465737420526f6f74204341301e170d3230303130313030303030305a170d3430303130313030303030305a3049310b300906035504060c025553310a3008060355040a0c01543122
    _seed_hex src/fuzz/corpus_webauthn hostile_cert_empty_seq.bin 053000
    _seed_hex src/fuzz/corpus_webauthn valid_registration.bin 06000501020304050607
    _seed_hex src/fuzz/corpus_webauthn hostile_registration_challenge.bin 06020501020304050607
    _seed_hex src/fuzz/corpus_webauthn hostile_registration_origin.bin 06030501020304050607
    _seed_hex src/fuzz/corpus_webauthn hostile_registration_rpid.bin 06050501020304050607
    _seed_hex src/fuzz/corpus_webauthn hostile_registration_uv.bin 06070501020304050607
    _seed_hex src/fuzz/corpus_webauthn hostile_registration_backup.bin 06080501020304050607
    _seed_hex src/fuzz/corpus_webauthn hostile_registration_untrusted.bin 060d0501020304050607
    _seed_hex src/fuzz/corpus_webauthn hostile_registration_trailing.bin 06120501020304050607
    ;;
  fsops_glob-seeds)
    rm -rf src/fuzz/corpus_fsops_glob; mkdir -p src/fuzz/corpus_fsops_glob
    _seed_hex src/fuzz/corpus_fsops_glob hostile_expand_bracket_comma.bin 017b5b612c625d7d787b2c7d0078
    _seed_hex src/fuzz/corpus_fsops_glob hostile_expand_limit.bin 017b612c627d7b632c647d7b652c667d7b672c687d7b692c6a7d7b6b2c6c7d7b6d2c6e7d7b6f2c707d7b712c727d7b732c747d7b752c767d7b772c787d7b792c7a7d0061636b
    _seed_hex src/fuzz/corpus_fsops_glob hostile_expand_limit_exact.bin 017b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d0061
    _seed_hex src/fuzz/corpus_fsops_glob hostile_expand_limit_plus1.bin 017b7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d7b612c627d2c637d0063
    _seed_hex src/fuzz/corpus_fsops_glob hostile_expand_nocomma_outer.bin 017b787b612c627d7d7b7d007b78617d
    _seed_hex src/fuzz/corpus_fsops_glob hostile_glob_bracket_first.bin 005b5d5d2a005d5d5d
    _seed_hex src/fuzz/corpus_fsops_glob hostile_glob_range_high_negated.bin 005b21612d635d0063
    _seed_hex src/fuzz/corpus_fsops_glob hostile_glob_unterminated.bin 00615b6200615b62
    _seed_hex src/fuzz/corpus_fsops_glob hostile_path_dotdot.bin 022e2e2f2e2e2f2e2e002f
    _seed_hex src/fuzz/corpus_fsops_glob valid_expand_inner_comma.bin 017b612c7b622c637d647d006264
    _seed_hex src/fuzz/corpus_fsops_glob valid_expand_nested.bin 017372632f7b612c627b632c647d7d2f2a2e7b6a732c74737d007372632f62642f782e7473
    _seed_hex src/fuzz/corpus_fsops_glob valid_glob_class.bin 005b21612d635d3f7800647178
    _seed_hex src/fuzz/corpus_fsops_glob valid_glob_range_low.bin 005b612d635d78006178
    _seed_hex src/fuzz/corpus_fsops_glob valid_glob_star.bin 002a2e63006d61696e2e63
    _seed_hex src/fuzz/corpus_fsops_glob valid_path_rel.bin 02612f2e2f622f2f2e2e2f632f00612f622f2e2e2f2e2e2f78
    ;;
  wg_conf-seeds)
    rm -rf src/fuzz/corpus_wg_conf; mkdir -p src/fuzz/corpus_wg_conf
    _seed_hex src/fuzz/corpus_wg_conf hostile_dupes.bin 005b496e746572666163655d0a5b496e746572666163655d0a507269766174654b6579203d2079416e7a3554462b6c58584a74653134746a69337a6c4d4e712b68643272595549674a4267423366426d6b5f0a4c697374656e506f7274203d2036353533360a5b506565725d0a456e64706f696e74203d205b312e322e332e345d3a300a416c6c6f776564495073203d2031302e302e302e312f33332c2c2c202c0a5075626c69634b65790a
    _seed_hex src/fuzz/corpus_wg_conf valid_crlf.bin 035b496e746572666163655d0d0a507269766174654b65793d79416e7a3554462b6c58584a74653134746a69337a6c4d4e712b68643272595549674a4267423366426d6b3d0d0a5b506565725d0d0a456e64706f696e74203d203139322e302e322e313a310d0a416c6c6f776564495073203d20302e302e302e302f300d0a
    _seed_hex src/fuzz/corpus_wg_conf valid_full.bin 005b496e746572666163655d0a507269766174654b6579203d2079416e7a3554462b6c58584a74653134746a69337a6c4d4e712b68643272595549674a4267423366426d6b3d0a4c697374656e506f7274203d2035313832300a41646472657373203d2031302e302e302e312f32342c20666430303a3a312f36340a4d5455203d20313432300a444e53203d20312e312e312e310a0a5b506565725d0a5075626c69634b6579203d2078544942413572626f55766e483468746f646a623665363937516a4c455274314e4142346d5a71703844673d0a5072657368617265644b6579203d20414141414141414141414141414141414141414141414141414141414141414141414141414141414141413d0a456e64706f696e74203d205b666430303a3a325d3a35313832300a416c6c6f776564495073203d2031302e302e302e322f33322c203a3a2f300a50657273697374656e744b656570616c697665203d2032350a2320656e640a
    _seed_hex src/fuzz/corpus_wg_conf valid_gen.bin 01010000020003000702000001050c000102030405060708090a0b0c0d0e0f100100010e030101c8050102030405060708090a0b0c0d0e0f10021003020004
    ;;
  wg_ip-seeds)
    rm -rf src/fuzz/corpus_wg_ip; mkdir -p src/fuzz/corpus_wg_ip
    _seed_hex src/fuzz/corpus_wg_ip hostile_frag_opts.bin 014600000000002000400600000a0000010a000002010101010050005000000000000000005002100000000000
    _seed_hex src/fuzz/corpus_wg_ip hostile_v6chain.bin 006000000000200040fd000000000000000000000000000001fd0000000000000000000000000000023c000104000000002b000000000000002c000000000000000000000000000000
    _seed_hex src/fuzz/corpus_wg_ip valid_echo6.bin 016000000000003a40fd000000000000000000000000000001fd000000000000000000000000000002800000000001000170696e67
    _seed_hex src/fuzz/corpus_wg_ip valid_udp4.bin 014500000000004000401100000a0000010a00000204d200350000000068656c6c6f
    ;;
  pty-seeds)
    rm -rf src/fuzz/corpus_pty; mkdir -p src/fuzz/corpus_pty
    _seed_hex src/fuzz/corpus_pty valid_roundtrip.bin 001000100000b80b02000003a00f05d00706000007881302000003ffff
    _seed_hex src/fuzz/corpus_pty hostile_caps.bin 030100010000e80302000003000105020005ffff06000007ffff
    _seed_hex src/fuzz/corpus_pty hostile_peer_close.bin 01ff0fff0f00e80307070003ff0005000106000002000003ffff
    ;;
  wg_tun-seeds)
    rm -rf src/fuzz/corpus_wg_tun; mkdir -p src/fuzz/corpus_wg_tun
    _seed_hex src/fuzz/corpus_wg_tun hostile_big.bin 7574756e323134373438333634370d05014500009d00050000000000
    _seed_hex src/fuzz/corpus_wg_tun valid_rt.bin 7574756e370200144500001400000000401100000a0000010a00000205002860000000000011400102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728800000
    ;;
  ssh_wire-seeds)
    rm -rf src/fuzz/corpus_ssh_wire; mkdir -p src/fuzz/corpus_ssh_wire
    _seed_hex src/fuzz/corpus_ssh_wire hostile_b64_afterpad.bin 085a6d39760a20596d46793d78
    _seed_hex src/fuzz/corpus_ssh_wire hostile_pubkey_lines.bin 0509207373682d656432353531392d636572742d763031406f70656e7373682e636f6d204141414149484e7a6143316c5a4449314e5445354c574e6c636e5174646a4178514739775a57357a63326775593239740d0a2320630a0a736b2d7373682d65643235353139406f70656e7373682e636f6d203d3d3d3d0a
    _seed_hex src/fuzz/corpus_ssh_wire valid_b64.bin 014141414143334e7a6143316c5a4449314e5445354141414149413d3d
    _seed_hex src/fuzz/corpus_ssh_wire valid_cert.bin 0400010002020005616c69636503626f62010000010c31302e302e302e302f323430000001020000
    _seed_hex src/fuzz/corpus_ssh_wire valid_cert_force.bin 0400010001010405616c696365000000000e6563686f2068693b206c73202d6c00000001020000
    _seed_hex src/fuzz/corpus_ssh_wire valid_cert_srcaddr.bin 040000000101000105616c69636500010101000101200101000100000000000000000000000000000000000000000000000000000000000000000101
    _seed_hex src/fuzz/corpus_ssh_wire valid_namelist.bin 020b7373682d656432353531390001020001
    _seed_hex src/fuzz/corpus_ssh_wire valid_pubgen.bin 06021b206162636465666768696a6b6c6d6e6f707172737475767778797a30313233
    _seed_hex src/fuzz/corpus_ssh_wire valid_pubkey.bin 057373682d65643235353139204141414143334e7a6143316c5a4449314e54453541414141494f4d71716e6b567a726d3053644736554f6f714b4c73616267483543396f6b5769306468326c39474b4a6c207573657240680a
    _seed_hex src/fuzz/corpus_ssh_wire valid_reader.bin 000600010203000200000003616263050000000109
    _seed_hex src/fuzz/corpus_ssh_wire valid_writer.bin 03004101deadbeef020568656c6c6f030300008003020001
    ;;
  wireguard-seeds)
    rm -rf src/fuzz/corpus_wireguard; mkdir -p src/fuzz/corpus_wireguard
    _seed_hex src/fuzz/corpus_wireguard hostile_data_mtu.bin 030405dc000000000000000000
    _seed_hex src/fuzz/corpus_wireguard hostile_hs_cookie.bin 040201000501
    _seed_hex src/fuzz/corpus_wireguard hostile_replay_window.bin 0107020001000003000100000103040102010001000003010104000100060101
    _seed_hex src/fuzz/corpus_wireguard valid_aip.bin 0200000105080000000105180100010107400205000105050001050200010508040001050300010001000001050900
    _seed_hex src/fuzz/corpus_wireguard valid_data.bin 03010040000000000700000009111111111111111111111111111111111111111111111111111111111111111168656c6c6f
    _seed_hex src/fuzz/corpus_wireguard valid_feed_init.bin 060000
    _seed_hex src/fuzz/corpus_wireguard valid_hs_init.bin 040001000501
    _seed_hex src/fuzz/corpus_wireguard valid_hs_resp_mac2.bin 040100005001
    _seed_hex src/fuzz/corpus_wireguard valid_replay.bin 010000010000010002010600010205010302010003070104000107100001030101060101
    ;;
  wg_tcp-seeds)
    rm -rf src/fuzz/corpus_wg_tcp; mkdir -p src/fuzz/corpus_wg_tcp
    _seed_hex src/fuzz/corpus_wg_tcp hostile_loop_corrupt_pause.bin 01020002000200020000400a01004008000502000a01020009030200
    _seed_hex src/fuzz/corpus_wg_tcp hostile_loop_v6_loss.bin 02010002000200020000ff00ff0701030209030200040306000200090302000200
    _seed_hex src/fuzz/corpus_wg_tcp valid_loop_v4.bin 010001020002000200001402000200010502000200090202000b00020002000200
    _seed_hex src/fuzz/corpus_wg_tcp valid_raw_syn.bin 000a14005001bb00000000000000005002ffff00000000
    ;;
  sftp_codec-seeds)
    rm -rf src/fuzz/corpus_sftp_codec; mkdir -p src/fuzz/corpus_sftp_codec
    _seed_hex src/fuzz/corpus_sftp_codec hostile_ext_count.bin 008000000000000041
    _seed_hex src/fuzz/corpus_sftp_codec hostile_short_size.bin 0000000001000000
    _seed_hex src/fuzz/corpus_sftp_codec valid_attrs_all.bin 000000000f0000000000001000000003e8000003e8000081a46500000065000001
    _seed_hex src/fuzz/corpus_sftp_codec valid_attrs_ext.bin 0080000004000081a400000001000000036578740000000176
    _seed_hex src/fuzz/corpus_sftp_codec valid_gen_ext.bin 010000000f00000000ffffffff0000000100000002000041ed00000000000000000302016101620163016401650166
    _seed_hex src/fuzz/corpus_sftp_codec valid_longname_suid.bin 020000cded000003e80000000000000000000010006500000066696c65206e616d652e747874
    _seed_hex src/fuzz/corpus_sftp_codec valid_status.bin 03000000657061796c6f6164
    ;;
  bceval-seeds)
    mkdir -p .obj src/fuzz/corpus_bceval
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_bc_read_safety.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/bceval_seeds || return 1
    ./.obj/bceval_seeds --emit-seeds src/fuzz/corpus_bceval || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_bc_operands.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/bc_operands_seeds || return 1
    ./.obj/bc_operands_seeds --emit-seeds src/fuzz/corpus_bceval ;;
  test-stack-limit)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_stack_limit.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_stack_limit || return 1
    ./.obj/test_stack_limit ;;
  test-native-interrupt-boundary)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_native_interrupt_boundary.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_native_interrupt_boundary || return 1
    ./.obj/test_native_interrupt_boundary ;;
  test-native-interrupt-boundary-switch)
    mkdir -p .obj
    _ctest_engine_san_switch_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_native_interrupt_boundary.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_native_interrupt_boundary_switch || return 1
    ./.obj/test_native_interrupt_boundary_switch ;;
  test-native-borrow-switch)
    mkdir -p .obj
    _ctest_engine_san_switch_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_native_borrow_switch.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_native_borrow_switch || return 1
    ./.obj/test_native_borrow_switch ;;
  test-fiber-stack-switch)
    mkdir -p .obj
    _ctest_engine_san_switch_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_fiber_stack_switch.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_fiber_stack_switch || return 1
    ./.obj/test_fiber_stack_switch ;;
  test-interrupt-api)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_interrupt_api.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_interrupt_api || return 1
    ./.obj/test_interrupt_api ;;
  test-class-strict-oom)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_class_strict_oom.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_class_strict_oom || return 1
    ./.obj/test_class_strict_oom ;;
  test-class-unregistered)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_class_unregistered.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_class_unregistered || return 1
    ./.obj/test_class_unregistered ;;
  test-oom-web)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-oom-web needs the configured build objects"; return 1; }
    local webobjs="" webo webskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for webo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$webskip" in *" $OBJDIR/$webo.o "*) continue ;; esac
      webobjs="$webobjs $OBJDIR/$webo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_oom_web" tests/core/test_oom_web.c $webobjs $ENG_LIBS || return 1
    "$OBJDIR/test_oom_web" ;;
  test-presize-oom-switch)
    mkdir -p .obj
    _ctest_engine_san_switch_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_presize_oom.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_presize_oom_switch || return 1
    ./.obj/test_presize_oom_switch ;;
  test-newstringlen-utf8)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-newstringlen-utf8 needs the configured build objects"; return 1; }
    local uobjs="" uo uskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for uo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$uskip" in *" $OBJDIR/$uo.o "*) continue ;; esac
      uobjs="$uobjs $OBJDIR/$uo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_newstringlen_utf8" tests/core/test_newstringlen_utf8.c $uobjs $ENG_LIBS || return 1
    "$OBJDIR/test_newstringlen_utf8" ;;
  test-presize-oom)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-presize-oom needs the configured build objects"; return 1; }
    local zobjs="" zo zskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for zo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$zskip" in *" $OBJDIR/$zo.o "*) continue ;; esac
      zobjs="$zobjs $OBJDIR/$zo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_presize_oom" tests/core/test_presize_oom.c $zobjs $ENG_LIBS || return 1
    "$OBJDIR/test_presize_oom" ;;
  test-gc-dead-context)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-gc-dead-context needs the configured build objects"; return 1; }
    local gobjs="" go gskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for go in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$gskip" in *" $OBJDIR/$go.o "*) continue ;; esac
      gobjs="$gobjs $OBJDIR/$go.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_gc_dead_context" tests/core/test_gc_dead_context.c $gobjs $ENG_LIBS || return 1
    "$OBJDIR/test_gc_dead_context" ;;
  test-array-poll)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-array-poll needs the configured build objects"; return 1; }
    local aobjs="" ao askip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for ao in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$askip" in *" $OBJDIR/$ao.o "*) continue ;; esac
      aobjs="$aobjs $OBJDIR/$ao.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_array_poll" tests/core/test_array_poll.c $aobjs $ENG_LIBS || return 1
    "$OBJDIR/test_array_poll" ;;
  test-native-borrow)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-native-borrow needs the configured build objects"; return 1; }
    local bobjs="" bo bskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for bo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$bskip" in *" $OBJDIR/$bo.o "*) continue ;; esac
      bobjs="$bobjs $OBJDIR/$bo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_native_borrow" tests/core/test_native_borrow.c $bobjs $ENG_LIBS || return 1
    "$OBJDIR/test_native_borrow" ;;
  test-fiber-stack)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-fiber-stack needs the configured build objects"; return 1; }
    local kobjs="" ko kskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for ko in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$kskip" in *" $OBJDIR/$ko.o "*) continue ;; esac
      kobjs="$kobjs $OBJDIR/$ko.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_fiber_stack" tests/core/test_fiber_stack.c $kobjs $ENG_LIBS || return 1
    "$OBJDIR/test_fiber_stack" ;;
  test-string-poll)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-string-poll needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_string_poll" tests/core/test_string_poll.c $pobjs $ENG_LIBS || return 1
    "$OBJDIR/test_string_poll" ;;
  test-global-load-rejects|test-setproto-oom|test-serialize-interrupt-api)
    local gsrc=tests/core/${1//-/_}.c gbin=${1//-/_}
    [ "$1" = test-serialize-interrupt-api ] && gsrc=tests/serialize/$gbin.c
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: $1 needs the configured build objects"; return 1; }
    local gobjs="" go gskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for go in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$gskip" in *" $OBJDIR/$go.o "*) continue ;; esac
      gobjs="$gobjs $OBJDIR/$go.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/$gbin" "$gsrc" $gobjs $ENG_LIBS || return 1
    "$OBJDIR/$gbin" ;;
  test-stream-interrupt-api)
    # links the engine minus the CLI/REPL entry objects (native modules included) into a one-shot-interrupt embedder
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-stream-interrupt-api needs the configured build objects"; return 1; }
    local sobjs="" so sskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for so in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$sskip" in *" $OBJDIR/$so.o "*) continue ;; esac
      sobjs="$sobjs $OBJDIR/$so.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_stream_interrupt_api" tests/stream/test_stream_interrupt_api.c $sobjs $ENG_LIBS || return 1
    "$OBJDIR/test_stream_interrupt_api" ;;
  test-interrupt-sites-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-interrupt-sites-api needs the configured build objects"; return 1; }
    local iobjs="" io iskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for io in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$iskip" in *" $OBJDIR/$io.o "*) continue ;; esac
      iobjs="$iobjs $OBJDIR/$io.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_interrupt_sites_api" tests/core/test_interrupt_sites_api.c $iobjs $ENG_LIBS || return 1
    "$OBJDIR/test_interrupt_sites_api" ;;
  test-docdb-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-docdb-api needs the configured build objects"; return 1; }
    local mobjs="" mo msrcs=""
    for mo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$mo" in
        dyna-cli|dyna-repl) ;;
        modules/docdb/*|core/docdb/*|core/bson/*) msrcs="$msrcs src/$mo.c" ;;
        *) mobjs="$mobjs $OBJDIR/$mo.o" ;;
      esac
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/core $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_docdb_api" tests/docdb/test_docdb_api.c $msrcs -Dmalloc=dda_malloc -Dcalloc=dda_calloc -Drealloc=dda_realloc $mobjs $ENG_LIBS || return 1
    "$OBJDIR/test_docdb_api" ;;
  test-file-reader-errno-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-file-reader-errno-api needs the configured build objects"; return 1; }
    local robjs="" ro rskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/file/file-reader.o "
    for ro in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$rskip" in *" $OBJDIR/$ro.o "*) continue ;; esac
      robjs="$robjs $OBJDIR/$ro.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/modules/file $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_file_reader_errno_api" tests/file/test_file_reader_errno_api.c src/modules/file/file-reader.c -Dread=fr_read -Dfree=fr_free $robjs $ENG_LIBS || return 1
    "$OBJDIR/test_file_reader_errno_api" ;;
  test-offload-backlog-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-offload-backlog-api needs the configured build objects"; return 1; }
    local bobjs="" bo bskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/core/dyn-pool.o "
    for bo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$bskip" in *" $OBJDIR/$bo.o "*) continue ;; esac
      bobjs="$bobjs $OBJDIR/$bo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/core -DDYN_POOL_RACE_WIDEN -Dusleep=ob_usleep -c src/core/dyn-pool.c -o "$OBJDIR/test_offload_backlog_pool.o" || return 1
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_offload_backlog_api" tests/async/test_offload_backlog_api.c "$OBJDIR/test_offload_backlog_pool.o" $bobjs $ENG_LIBS || return 1
    "$OBJDIR/test_offload_backlog_api" ;;
  test-offload-hop-interrupt-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-offload-hop-interrupt-api needs the configured build objects"; return 1; }
    local hobjs="" ho hskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for ho in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$hskip" in *" $OBJDIR/$ho.o "*) continue ;; esac
      hobjs="$hobjs $OBJDIR/$ho.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_offload_hop_interrupt_api" tests/async/test_offload_hop_interrupt_api.c $hobjs $ENG_LIBS || return 1
    "$OBJDIR/test_offload_hop_interrupt_api" ;;
  test-waker-race-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-waker-race-api needs the configured build objects"; return 1; }
    local kobjs="" ko kskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/libc/libc-event-loop.o "
    for ko in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$kskip" in *" $OBJDIR/$ko.o "*) continue ;; esac
      kobjs="$kobjs $OBJDIR/$ko.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/modules/libc -Dread=wk_read -c src/modules/libc/libc-event-loop.c -o "$OBJDIR/test_waker_race_loop.o" || return 1
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_waker_race_api" tests/async/test_waker_race_api.c "$OBJDIR/test_waker_race_loop.o" $kobjs $ENG_LIBS || return 1
    "$OBJDIR/test_waker_race_api" ;;
  test-webauthn-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-webauthn-api needs the configured build objects"; return 1; }
    local aobjs="" ao askip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/webauthn/webauthn-module.o $OBJDIR/modules/webauthn/webauthn-opts.o $OBJDIR/modules/webauthn/webauthn-ossl.o $OBJDIR/core/webauthnk/wak-att.o $OBJDIR/core/webauthnk/wak-client.o $OBJDIR/core/webauthnk/wak-verify.o "
    for ao in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$askip" in *" $OBJDIR/$ao.o "*) continue ;; esac
      aobjs="$aobjs $OBJDIR/$ao.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/core $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_webauthn_api" tests/webauthn/test_webauthn_api.c src/modules/webauthn/webauthn-module.c src/modules/webauthn/webauthn-opts.c src/modules/webauthn/webauthn-ossl.c src/core/webauthnk/wak-att.c src/core/webauthnk/wak-client.c src/core/webauthnk/wak-verify.c -Dmalloc=pm_t_malloc -Dcalloc=pm_t_calloc -Drealloc=pm_t_realloc $aobjs $ENG_LIBS || return 1
    "$OBJDIR/test_webauthn_api" ;;
  test-fido-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-fido-api needs the configured build objects"; return 1; }
    local fobjs="" fo fskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/fido/fido-module.o $OBJDIR/modules/fido/fido-ossl.o $OBJDIR/core/ctapk/ctap-client.o $OBJDIR/core/ctapk/ctap-msg.o "
    for fo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$fskip" in *" $OBJDIR/$fo.o "*) continue ;; esac
      fobjs="$fobjs $OBJDIR/$fo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/core $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_fido_api" tests/fido/test_fido_api.c src/modules/fido/fido-module.c src/modules/fido/fido-ossl.c src/core/ctapk/ctap-client.c src/core/ctapk/ctap-msg.c -Dmalloc=pm_t_malloc -Dcalloc=pm_t_calloc -Drealloc=pm_t_realloc $fobjs $ENG_LIBS || return 1
    "$OBJDIR/test_fido_api" ;;
  test-wst-interrupt-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-wst-interrupt-api needs the configured build objects"; return 1; }
    local wobjs="" wo wskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for wo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$wskip" in *" $OBJDIR/$wo.o "*) continue ;; esac
      wobjs="$wobjs $OBJDIR/$wo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_wst_interrupt_api" tests/stream/test_wst_interrupt_api.c $wobjs $ENG_LIBS || return 1
    "$OBJDIR/test_wst_interrupt_api" ;;
  test-file-async-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-file-async-api needs the configured build objects"; return 1; }
    local fobjs="" fo fskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/file/file-module.o $OBJDIR/modules/file/file-fs.o $OBJDIR/modules/file/file-filecopy.o $OBJDIR/modules/file/file-ahandle.o "
    for fo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$fskip" in *" $OBJDIR/$fo.o "*) continue ;; esac
      fobjs="$fobjs $OBJDIR/$fo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/modules/file $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_file_async_api" tests/file/test_file_async_api.c src/modules/file/file-module.c src/modules/file/file-fs.c src/modules/file/file-filecopy.c src/modules/file/file-ahandle.c -Dmalloc=fa_t_malloc -Drealloc=fa_t_realloc -Dfree=fa_t_free -Ddyn_aio_offload=fa_t_offload -Ddyn_net_reactor_acquire=fa_t_acquire $fobjs $ENG_LIBS || return 1
    "$OBJDIR/test_file_async_api" ;;
  test-parser-optional-chain-atom)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-parser-optional-chain-atom needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_parser_optional_chain_atom" tests/core/test_parser_optional_chain_atom.c $pobjs $ENG_LIBS || return 1
    "$OBJDIR/test_parser_optional_chain_atom" ;;
  test-parser-param-binding)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-parser-param-binding needs the configured build objects"; return 1; }
    local qobjs="" qo qskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for qo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$qskip" in *" $OBJDIR/$qo.o "*) continue ;; esac
      qobjs="$qobjs $OBJDIR/$qo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Itests/lib $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_parser_param_binding" tests/core/test_parser_param_binding.c $qobjs $ENG_LIBS || return 1
    "$OBJDIR/test_parser_param_binding" ;;
  test-crypto-offload-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-crypto-offload-api needs the configured build objects"; return 1; }
    local cobjs="" co cskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o"
    for co in rsa ec curve25519 jwt hmac module; do cskip="$cskip $OBJDIR/modules/crypto/crypto-$co.o"; done
    cskip="$cskip "
    for co in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$cskip" in *" $OBJDIR/$co.o "*) continue ;; esac
      cobjs="$cobjs $OBJDIR/$co.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/core -Isrc/modules/crypto $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_crypto_offload_api" tests/crypto/test_crypto_offload_api.c src/modules/crypto/crypto-rsa.c src/modules/crypto/crypto-ec.c src/modules/crypto/crypto-curve25519.c src/modules/crypto/crypto-jwt.c src/modules/crypto/crypto-hmac.c src/modules/crypto/crypto-module.c -Dmalloc=oa_malloc $cobjs $ENG_LIBS || return 1
    "$OBJDIR/test_crypto_offload_api" ;;
  test-crypto-argon2-oom)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-crypto-argon2-oom needs the configured build objects"; return 1; }
    local aobjs="" ao askip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/crypto/crypto-argon2.o "
    for ao in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$askip" in *" $OBJDIR/$ao.o "*) continue ;; esac
      aobjs="$aobjs $OBJDIR/$ao.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/core -Isrc/modules/crypto $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_crypto_argon2_oom" tests/crypto/test_crypto_argon2_oom.c src/modules/crypto/crypto-argon2.c -Dmalloc=a2_t_malloc $aobjs $ENG_LIBS || return 1
    "$OBJDIR/test_crypto_argon2_oom" ;;
  test-cli-qbc-trust)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-cli-qbc-trust needs the configured build objects"; return 1; }
    local qobjs="" qo
    for qo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      [ "$OBJDIR/$qo.o" = "$OBJDIR/dyna-cli.o" ] || qobjs="$qobjs $OBJDIR/$qo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_cli_qbc_trust" tests/core/test_cli_qbc_trust.c "$OBJDIR/dyna-repl.o" $qobjs $ENG_LIBS || return 1
    "$OBJDIR/test_cli_qbc_trust" ;;
  test-ossl-atexit-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-ossl-atexit-api needs the configured build objects"; return 1; }
    local aobjs="" ao askip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for ao in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$askip" in *" $OBJDIR/$ao.o "*) continue ;; esac
      aobjs="$aobjs $OBJDIR/$ao.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_crypto_ossl_atexit_api" tests/crypto/test_crypto_ossl_atexit_api.c $aobjs $ENG_LIBS || return 1
    "$OBJDIR/test_crypto_ossl_atexit_api" ;;
  test-http-cookiejar-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-http-cookiejar-api needs the configured build objects"; return 1; }
    local cobjs="" co cskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/core/httpk/httpk-cookie.o "
    for co in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$cskip" in *" $OBJDIR/$co.o "*) continue ;; esac
      cobjs="$cobjs $OBJDIR/$co.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_http_cookiejar_api" tests/http/test_http_cookiejar_api.c src/core/httpk/httpk-cookie.c -Dmalloc=cj_t_malloc -Drealloc=cj_t_realloc $cobjs $ENG_LIBS || return 1
    "$OBJDIR/test_http_cookiejar_api" ;;
  test-net-interrupt-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-net-interrupt-api needs the configured build objects"; return 1; }
    local nobjs="" no nskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for no in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$nskip" in *" $OBJDIR/$no.o "*) continue ;; esac
      nobjs="$nobjs $OBJDIR/$no.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_net_interrupt_api" tests/net/test_net_interrupt_api.c $nobjs $ENG_LIBS || return 1
    "$OBJDIR/test_net_interrupt_api" ;;
  test-module-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-module-isweep needs the configured build objects"; return 1; }
    local mobjs="" mo mskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for mo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$mskip" in *" $OBJDIR/$mo.o "*) continue ;; esac
      mobjs="$mobjs $OBJDIR/$mo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_module_isweep" tests/core/test_module_isweep.c $mobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_module_isweep" tests/core/test_module_isweep.c $mobjs ;;
  test-cron-stop-interrupt-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-cron-stop-interrupt-api needs the configured build objects"; return 1; }
    local zobjs="" zo zskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for zo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$zskip" in *" $OBJDIR/$zo.o "*) continue ;; esac
      zobjs="$zobjs $OBJDIR/$zo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_cron_stop_interrupt_api" tests/cron/test_cron_stop_interrupt_api.c $zobjs $ENG_LIBS || return 1
    "$OBJDIR/test_cron_stop_interrupt_api" ;;
  test-jobqueue-close-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-jobqueue-close-api needs the configured build objects"; return 1; }
    local zobjs="" zo zskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for zo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$zskip" in *" $OBJDIR/$zo.o "*) continue ;; esac
      zobjs="$zobjs $OBJDIR/$zo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_jobqueue_close_api" tests/jobqueue/test_jobqueue_close_api.c $zobjs $ENG_LIBS || return 1
    "$OBJDIR/test_jobqueue_close_api" ;;
  test-http-ws-oom-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-http-ws-oom-api needs the configured build objects"; return 1; }
    local zobjs="" zo zskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for zo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$zskip" in *" $OBJDIR/$zo.o "*) continue ;; esac
      zobjs="$zobjs $OBJDIR/$zo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_http_ws_oom_api" tests/http/test_http_ws_oom_api.c $zobjs $ENG_LIBS || return 1
    "$OBJDIR/test_http_ws_oom_api" ;;
  test-sqlite-oom-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-sqlite-oom-api needs the configured build objects"; return 1; }
    local qargs; qargs=$(_sqlite_args) || { echo "SKIP: test-sqlite-oom-api needs SQLite via pkg-config ALL-SKIP"; exit 0; }
    local qobjs="" qo qskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/sqlite/sqlite-exec.o "
    for qo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$qskip" in *" $OBJDIR/$qo.o "*) continue ;; esac
      qobjs="$qobjs $OBJDIR/$qo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc -Isrc/core -Dmalloc=sq_t_malloc -Dsqlite3_prepare_v2=sq_t_prepare -Dsqlite3_finalize=sq_t_finalize \
      -c src/modules/sqlite/sqlite-exec.c -o "$OBJDIR/sqlite-exec-sqt.o" ${qargs%% -L*} || return 1
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_sqlite_oom_api" tests/sqlite/test_sqlite_oom_api.c "$OBJDIR/sqlite-exec-sqt.o" $qobjs $ENG_LIBS $qargs || return 1
    "$OBJDIR/test_sqlite_oom_api" ;;
  test-cron-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-cron-isweep needs the configured build objects"; return 1; }
    local cobjs="" co cskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for co in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$cskip" in *" $OBJDIR/$co.o "*) continue ;; esac
      cobjs="$cobjs $OBJDIR/$co.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_cron_isweep" tests/cron/test_cron_isweep.c $cobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_cron_isweep" tests/cron/test_cron_isweep.c $cobjs ;;
  test-mesh-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-mesh-isweep needs the configured build objects"; return 1; }
    local cobjs="" co cskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for co in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$cskip" in *" $OBJDIR/$co.o "*) continue ;; esac
      cobjs="$cobjs $OBJDIR/$co.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_mesh_isweep" tests/mesh/test_mesh_isweep.c $cobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_mesh_isweep" tests/mesh/test_mesh_isweep.c $cobjs ;;
  test-jobqueue-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-jobqueue-isweep needs the configured build objects"; return 1; }
    local cobjs="" co cskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for co in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$cskip" in *" $OBJDIR/$co.o "*) continue ;; esac
      cobjs="$cobjs $OBJDIR/$co.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_jobqueue_isweep" tests/jobqueue/test_jobqueue_isweep.c $cobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_jobqueue_isweep" tests/jobqueue/test_jobqueue_isweep.c $cobjs ;;
  test-kv-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-kv-isweep needs the configured build objects"; return 1; }
    local cobjs="" co cskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for co in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$cskip" in *" $OBJDIR/$co.o "*) continue ;; esac
      cobjs="$cobjs $OBJDIR/$co.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_kv_isweep" tests/kv/test_kv_isweep.c $cobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_kv_isweep" tests/kv/test_kv_isweep.c $cobjs ;;
  test-sql-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-sql-isweep needs the configured build objects"; return 1; }
    local qobjs="" qo qskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for qo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$qskip" in *" $OBJDIR/$qo.o "*) continue ;; esac
      qobjs="$qobjs $OBJDIR/$qo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_sql_isweep" tests/sql/test_sql_isweep.c $qobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_sql_isweep" tests/sql/test_sql_isweep.c $qobjs ;;
  test-fts-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-fts-isweep needs the configured build objects"; return 1; }
    local fobjs="" fo fskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for fo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$fskip" in *" $OBJDIR/$fo.o "*) continue ;; esac
      fobjs="$fobjs $OBJDIR/$fo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_fts_isweep" tests/fts/test_fts_isweep.c $fobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_fts_isweep" tests/fts/test_fts_isweep.c $fobjs ;;
  test-async-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-async-isweep needs the configured build objects"; return 1; }
    local aobjs="" ao askip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for ao in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$askip" in *" $OBJDIR/$ao.o "*) continue ;; esac
      aobjs="$aobjs $OBJDIR/$ao.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_async_isweep" tests/async/test_async_isweep.c $aobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_async_isweep" tests/async/test_async_isweep.c $aobjs ;;
  test-nn-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-nn-isweep needs the configured build objects"; return 1; }
    local nobjs="" no nskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for no in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$nskip" in *" $OBJDIR/$no.o "*) continue ;; esac
      nobjs="$nobjs $OBJDIR/$no.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_nn_isweep" tests/nn/test_nn_isweep.c $nobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_nn_isweep" tests/nn/test_nn_isweep.c $nobjs ;;
  test-orchain-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-orchain-isweep needs the configured build objects"; return 1; }
    local oobjs="" oo oskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for oo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$oskip" in *" $OBJDIR/$oo.o "*) continue ;; esac
      oobjs="$oobjs $OBJDIR/$oo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_orchain_isweep" tests/core/test_orchain_isweep.c $oobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_orchain_isweep" tests/core/test_orchain_isweep.c $oobjs ;;
  test-initfail-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-initfail-isweep needs the configured build objects"; return 1; }
    local oobjs="" oo oskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for oo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$oskip" in *" $OBJDIR/$oo.o "*) continue ;; esac
      oobjs="$oobjs $OBJDIR/$oo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_initfail_isweep" tests/core/test_initfail_isweep.c $oobjs $ENG_LIBS || return 1
    "$OBJDIR/test_initfail_isweep" ;;
  test-vec-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-vec-isweep needs the configured build objects"; return 1; }
    local vobjs="" vo vskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for vo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$vskip" in *" $OBJDIR/$vo.o "*) continue ;; esac
      vobjs="$vobjs $OBJDIR/$vo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_vec_isweep" tests/vec/test_vec_isweep.c $vobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_vec_isweep" tests/vec/test_vec_isweep.c $vobjs ;;
  test-posix-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-posix-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_posix_isweep" tests/posix/test_posix_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_posix_isweep" tests/posix/test_posix_isweep.c $pobjs ;;
  test-term-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-term-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_term_isweep" tests/term/test_term_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_term_isweep" tests/term/test_term_isweep.c $pobjs ;;
  test-args-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-args-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_args_isweep" tests/args/test_args_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_args_isweep" tests/args/test_args_isweep.c $pobjs ;;
  test-docdb-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-docdb-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_docdb_isweep" tests/docdb/test_docdb_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_docdb_isweep" tests/docdb/test_docdb_isweep.c $pobjs ;;
  test-pty-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-pty-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_pty_isweep" tests/pty/test_pty_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_pty_isweep" tests/pty/test_pty_isweep.c $pobjs ;;
  test-term-prompt-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-term-prompt-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_term_prompt_isweep" tests/term/test_term_prompt_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_term_prompt_isweep" tests/term/test_term_prompt_isweep.c $pobjs ;;
  test-term-format-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-term-format-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_term_format_isweep" tests/term/test_term_format_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_term_format_isweep" tests/term/test_term_format_isweep.c $pobjs ;;
  test-term-grid-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-term-grid-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_term_grid_isweep" tests/term/test_term_grid_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_term_grid_isweep" tests/term/test_term_grid_isweep.c $pobjs ;;
  test-term-image-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-term-image-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_term_image_isweep" tests/term/test_term_image_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_term_image_isweep" tests/term/test_term_image_isweep.c $pobjs ;;
  test-tkk-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-tkk-isweep needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_tkk_isweep" tests/term/test_tkk_isweep.c $pobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_tkk_isweep" tests/term/test_tkk_isweep.c $pobjs ;;
  test-tty-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-tty-isweep needs the configured build objects"; return 1; }
    local tobjs="" to tskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for to in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$tskip" in *" $OBJDIR/$to.o "*) continue ;; esac
      tobjs="$tobjs $OBJDIR/$to.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_tty_isweep" tests/term/test_tty_isweep.c $tobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_tty_isweep" tests/term/test_tty_isweep.c $tobjs ;;
  test-nlp-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-nlp-isweep needs the configured build objects"; return 1; }
    local nobjs="" no nskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for no in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$nskip" in *" $OBJDIR/$no.o "*) continue ;; esac
      nobjs="$nobjs $OBJDIR/$no.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_nlp_isweep" tests/nlp/test_nlp_isweep.c $nobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_nlp_isweep" tests/nlp/test_nlp_isweep.c $nobjs ;;
  test-email-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-email-isweep needs the configured build objects"; return 1; }
    local nobjs="" no nskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for no in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$nskip" in *" $OBJDIR/$no.o "*) continue ;; esac
      nobjs="$nobjs $OBJDIR/$no.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_email_isweep" tests/email/test_email_isweep.c $nobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_email_isweep" tests/email/test_email_isweep.c $nobjs ;;
  test-vm-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-vm-isweep needs the configured build objects"; return 1; }
    local nobjs="" no nskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for no in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$nskip" in *" $OBJDIR/$no.o "*) continue ;; esac
      nobjs="$nobjs $OBJDIR/$no.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_vm_isweep" tests/vm/test_vm_isweep.c $nobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_vm_isweep" tests/vm/test_vm_isweep.c $nobjs ;;
  test-ffi-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-ffi-isweep needs the configured build objects"; return 1; }
    local nobjs="" no nskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for no in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$nskip" in *" $OBJDIR/$no.o "*) continue ;; esac
      nobjs="$nobjs $OBJDIR/$no.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_ffi_isweep" tests/ffi/test_ffi_isweep.c $nobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_ffi_isweep" tests/ffi/test_ffi_isweep.c $nobjs ;;
  test-nlp-batch-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-nlp-batch-isweep needs the configured build objects"; return 1; }
    local nobjs="" no nskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for no in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$nskip" in *" $OBJDIR/$no.o "*) continue ;; esac
      nobjs="$nobjs $OBJDIR/$no.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_nlp_batch_isweep" tests/nlp/test_nlp_batch_isweep.c $nobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_nlp_batch_isweep" tests/nlp/test_nlp_batch_isweep.c $nobjs ;;
  test-nlp-sketch-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-nlp-sketch-isweep needs the configured build objects"; return 1; }
    local nobjs="" no nskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for no in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$nskip" in *" $OBJDIR/$no.o "*) continue ;; esac
      nobjs="$nobjs $OBJDIR/$no.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_nlp_sketch_isweep" tests/nlp/test_nlp_sketch_isweep.c $nobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_nlp_sketch_isweep" tests/nlp/test_nlp_sketch_isweep.c $nobjs ;;
  test-unicode-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-unicode-isweep needs the configured build objects"; return 1; }
    local uobjs="" so uskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for so in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$uskip" in *" $OBJDIR/$so.o "*) continue ;; esac
      uobjs="$uobjs $OBJDIR/$so.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_unicode_isweep" tests/unicode/test_unicode_isweep.c $uobjs $ENG_LIBS || return 1
    isweep_sharded "$OBJDIR/test_unicode_isweep" tests/unicode/test_unicode_isweep.c $uobjs ;;
  test-stream-isweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-stream-isweep needs the configured build objects"; return 1; }
    local wobjs="" wo wskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for wo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$wskip" in *" $OBJDIR/$wo.o "*) continue ;; esac
      wobjs="$wobjs $OBJDIR/$wo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_stream_isweep" tests/stream/test_stream_isweep.c $wobjs $ENG_LIBS || return 1
    ISWEEP_NO_OOM=1 isweep_sharded "$OBJDIR/test_stream_isweep" tests/stream/test_stream_isweep.c $wobjs ;;
  test-stream-oomsweep)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-stream-oomsweep needs the configured build objects"; return 1; }
    local oobjs="" oo oskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for oo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$oskip" in *" $OBJDIR/$oo.o "*) continue ;; esac
      oobjs="$oobjs $OBJDIR/$oo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_stream_oomsweep" tests/stream/test_stream_isweep.c $oobjs $ENG_LIBS || return 1
    ISWEEP_OOM_ONLY=1 isweep_sharded "$OBJDIR/test_stream_oomsweep" tests/stream/test_stream_isweep.c $oobjs ;;
  test-exception-lost)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_exception_lost.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_exception_lost || return 1
    ./.obj/test_exception_lost ;;
  test-malloc-pool-model|jsmalloc-seeds)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_malloc_pool_model.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_malloc_pool_model || return 1
    if [ "$1" = jsmalloc-seeds ]; then mkdir -p src/fuzz/corpus_jsmalloc; ./.obj/test_malloc_pool_model --emit-seeds src/fuzz/corpus_jsmalloc; else ./.obj/test_malloc_pool_model; fi ;;
  test-oom-error-object)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_oom_error_object.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_oom_error_object || return 1
    ./.obj/test_oom_error_object ;;
  test-postgres-copy-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-postgres-copy-api needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/repl.o $OBJDIR/modules/postgres/postgres-copy.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_postgres_copy_api" tests/postgres/test_postgres_copy_api.c src/modules/postgres/postgres-copy.c -Dmalloc=pc_t_malloc -Dcalloc=pc_t_calloc -Drealloc=pc_t_realloc $pobjs $ENG_LIBS || return 1
    "$OBJDIR/test_postgres_copy_api" ;;
  test-postgres-cancel-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-postgres-cancel-api needs the configured build objects"; return 1; }
    local kobjs="" ko kskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/repl.o $OBJDIR/modules/postgres/postgres-cancel.o "
    for ko in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$kskip" in *" $OBJDIR/$ko.o "*) continue ;; esac
      kobjs="$kobjs $OBJDIR/$ko.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_postgres_cancel_api" tests/postgres/test_postgres_cancel_api.c src/modules/postgres/postgres-cancel.c -Dmalloc=pk_t_malloc -Dcalloc=pk_t_calloc -Drealloc=pk_t_realloc -Dstrdup=pk_t_strdup -Dfree=pk_t_free -Ddyn_net_reactor_acquire=pk_t_reactor $kobjs $ENG_LIBS || return 1
    "$OBJDIR/test_postgres_cancel_api" ;;
  test-postgres-conninfo-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-postgres-conninfo-api needs the configured build objects"; return 1; }
    local iobjs="" io iskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/repl.o $OBJDIR/modules/postgres/postgres-module.o $OBJDIR/modules/postgres/postgres-conninfo.o $OBJDIR/modules/postgres/postgres-protocol.o $OBJDIR/modules/postgres/postgres-query.o $OBJDIR/modules/postgres/postgres-query-queue.o $OBJDIR/modules/postgres/postgres-pipeline.o $OBJDIR/modules/postgres/postgres-copy.o $OBJDIR/modules/postgres/postgres-cancel.o $OBJDIR/modules/postgres/postgres-cps.o $OBJDIR/modules/postgres/postgres-statement-cache.o "
    for io in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$iskip" in *" $OBJDIR/$io.o "*) continue ;; esac
      iobjs="$iobjs $OBJDIR/$io.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_postgres_conninfo_api" tests/postgres/test_postgres_conninfo_api.c src/modules/postgres/postgres-module.c src/modules/postgres/postgres-conninfo.c src/modules/postgres/postgres-protocol.c src/modules/postgres/postgres-query.c src/modules/postgres/postgres-query-queue.c src/modules/postgres/postgres-pipeline.c src/modules/postgres/postgres-copy.c src/modules/postgres/postgres-cancel.c src/modules/postgres/postgres-cps.c src/modules/postgres/postgres-statement-cache.c -Dmalloc=ci_t_malloc -Dcalloc=ci_t_calloc -Drealloc=ci_t_realloc -Dstrdup=ci_t_strdup -Dfree=ci_t_free $iobjs $ENG_LIBS || return 1
    "$OBJDIR/test_postgres_conninfo_api" ;;
  test-postgres-scram-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-postgres-scram-api needs the configured build objects"; return 1; }
    local sobjs="" so sskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/repl.o $OBJDIR/modules/postgres/postgres-protocol.o "
    for so in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$sskip" in *" $OBJDIR/$so.o "*) continue ;; esac
      sobjs="$sobjs $OBJDIR/$so.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_postgres_scram_api" tests/postgres/test_postgres_scram_api.c src/modules/postgres/postgres-protocol.c -Dmalloc=ps_t_malloc -Dcalloc=ps_t_calloc -Drealloc=ps_t_realloc -Dstrdup=ps_t_strdup -Dfree=ps_t_free -Ddyn_aio_offload_cpu=ps_t_offload $sobjs $ENG_LIBS || return 1
    "$OBJDIR/test_postgres_scram_api" ;;
  test-tls-end-point)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-tls-end-point needs the configured build objects"; return 1; }
    local tobjs="" to
    for to in $ENG_NAT_OBJS; do tobjs="$tobjs $OBJDIR/$to.o"; done
    # shellcheck disable=SC2086
    $ENG_CC -O1 -g $ENG_CFLAGS -Isrc -o "$OBJDIR/test_tls_end_point" tests/net/test_tls_end_point.c $tobjs $ENG_LIBA $ENG_LDFLAGS $ENG_LIBS ${ENG_SQLITE_LIBS:-} || return 1
    OPENSSL="${OPENSSL:-$(command -v /opt/homebrew/bin/openssl || command -v openssl)}" "$OBJDIR/test_tls_end_point" ;;
  test-imap-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-imap-api needs the configured build objects"; return 1; }
    local iobjs="" io iskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/imap/imap-module.o $OBJDIR/modules/imap/imap-conn.o $OBJDIR/modules/imap/imap-data.o "
    for io in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$iskip" in *" $OBJDIR/$io.o "*) continue ;; esac
      iobjs="$iobjs $OBJDIR/$io.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_imap_api" tests/imap/test_imap_api.c src/modules/imap/imap-module.c src/modules/imap/imap-conn.c src/modules/imap/imap-data.c -Dmalloc=im_t_malloc -Dcalloc=im_t_calloc -Drealloc=im_t_realloc -Dstrdup=im_t_strdup $iobjs $ENG_LIBS || return 1
    "$OBJDIR/test_imap_api" ;;
  test-pop3-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-pop3-api needs the configured build objects"; return 1; }
    local pobjs="" po pskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/pop3/pop3-module.o $OBJDIR/modules/pop3/pop3-conn.o "
    for po in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$pskip" in *" $OBJDIR/$po.o "*) continue ;; esac
      pobjs="$pobjs $OBJDIR/$po.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_pop3_api" tests/pop3/test_pop3_api.c src/modules/pop3/pop3-module.c src/modules/pop3/pop3-conn.c -Dmalloc=pm_t_malloc -Dcalloc=pm_t_calloc -Drealloc=pm_t_realloc -Dstrdup=pm_t_strdup $pobjs $ENG_LIBS || return 1
    "$OBJDIR/test_pop3_api" ;;
  test-smpp-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-smpp-api needs the configured build objects"; return 1; }
    local sobjs="" so sskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/smpp/smpp-module.o $OBJDIR/modules/smpp/smpp-conn.o $OBJDIR/modules/smpp/smpp-eng.o "
    for so in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$sskip" in *" $OBJDIR/$so.o "*) continue ;; esac
      sobjs="$sobjs $OBJDIR/$so.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_smpp_api" tests/smpp/test_smpp_api.c src/modules/smpp/smpp-module.c src/modules/smpp/smpp-conn.c src/modules/smpp/smpp-eng.c -Dmalloc=pm_t_malloc -Dcalloc=pm_t_calloc -Drealloc=pm_t_realloc -Dstrdup=pm_t_strdup -Dfree=pm_t_free $sobjs $ENG_LIBS || return 1
    "$OBJDIR/test_smpp_api" ;;
  test-ftp-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-ftp-api needs the configured build objects"; return 1; }
    local fobjs="" fo fskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/ftp/ftp-module.o $OBJDIR/modules/ftp/ftp-conn.o $OBJDIR/modules/ftp/ftp-cmod.o $OBJDIR/modules/ftp/ftp-cli.o "
    for fo in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$fskip" in *" $OBJDIR/$fo.o "*) continue ;; esac
      fobjs="$fobjs $OBJDIR/$fo.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_ftp_api" tests/ftp/test_ftp_api.c src/modules/ftp/ftp-module.c src/modules/ftp/ftp-conn.c src/modules/ftp/ftp-cmod.c src/modules/ftp/ftp-cli.c -Dmalloc=fm_t_malloc -Dcalloc=fm_t_calloc -Drealloc=fm_t_realloc -Dstrdup=fm_t_strdup $fobjs $ENG_LIBS || return 1
    "$OBJDIR/test_ftp_api" ;;
  test-smtp-net-api)
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-smtp-net-api needs the configured build objects"; return 1; }
    local sobjs="" so sskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o $OBJDIR/modules/smtp/smtp-module.o $OBJDIR/modules/smtp/smtp-sopts.o $OBJDIR/modules/smtp/smtp-server.o $OBJDIR/modules/net-tcp/net-tcp-module.o "
    for so in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$sskip" in *" $OBJDIR/$so.o "*) continue ;; esac
      sobjs="$sobjs $OBJDIR/$so.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/test_smtp_net_api" tests/smtp/test_smtp_net_api.c src/modules/smtp/smtp-module.c src/modules/smtp/smtp-sopts.c src/modules/smtp/smtp-server.c src/modules/net-tcp/net-tcp-module.c -Dmalloc=sn_t_malloc -Dcalloc=sn_t_calloc -Drealloc=sn_t_realloc -Dstrdup=sn_t_strdup $sobjs $ENG_LIBS || return 1
    "$OBJDIR/test_smtp_net_api" ;;
  test-exit-teardown)
    mkdir -p .obj
    _ctest_engine_rel_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_exit_teardown.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_exit_teardown || return 1
    ./.obj/test_exit_teardown ;;
  test-backtrace-oom)
    mkdir -p .obj
    _ctest_engine_san_objs || return 1
    # shellcheck disable=SC2086
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_VERSION=\"x\" -I. -Isrc -Isrc/core \
      tests/core/test_backtrace_oom.c $PAR_CC_OBJS \
      -lm -lpthread -ldl -o .obj/test_backtrace_oom || return 1
    ./.obj/test_backtrace_oom ;;
  test-aio-sendfile-busy)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_aio_sendfile_busy.c src/dyna-aio.c src/dyna-evloop.c \
      src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c -lm -lpthread \
      -o .obj/test_aio_sendfile_busy || return 1
    ./.obj/test_aio_sendfile_busy ;;
  test-aio-hold-flush-order)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_aio_hold_flush_order.c -o .obj/test_aio_hold_flush_order || return 1
    ./.obj/test_aio_hold_flush_order ;;
  test-aio-hold-pool)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_aio_hold_pool.c -o .obj/test_aio_hold_pool || return 1
    ./.obj/test_aio_hold_pool ;;
  test-aio-udp-mmsg)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_aio_udp_mmsg.c src/dyna-evloop.c \
      src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c -lm -lpthread \
      -o .obj/test_aio_udp_mmsg || return 1
    ./.obj/test_aio_udp_mmsg ;;
  test-udp-batch)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_udp_batch.c src/dyna-udp.c src/dyna-aio.c src/dyna-evloop.c \
      src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c -lm -lpthread \
      -o .obj/test_udp_batch || return 1
    ./.obj/test_udp_batch ;;
  test-aio-cpu-offload)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_aio_cpu_offload.c src/dyna-aio.c src/dyna-evloop.c \
      src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c -lm -lpthread \
      -o .obj/test_aio_cpu_offload || return 1
    ./.obj/test_aio_cpu_offload ;;
  test-aio-connect-offload)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_aio_connect_offload.c src/dyna-aio.c src/dyna-evloop.c \
      src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c -lm -lpthread \
      -o .obj/test_aio_connect_offload || return 1
    ./.obj/test_aio_connect_offload ;;
  test-dns-foreign-answers)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES \
      -DCONFIG_NATIVE_MODULE_DNS -I. -Isrc -Isrc/core \
      -Isrc/modules/dns tests/dns/test_dns_foreign_answers.c src/dyna-aio.c src/dyna-evloop.c \
      src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c \
      src/core/dyn-prng.c src/core/dyn-dns.c src/cutils.c -lm -lpthread \
      -o .obj/test_dns_foreign_answers || return 1
    ./.obj/test_dns_foreign_answers ;;
  test-aio-disk)
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_aio_disk.c src/dyna-aio.c src/dyna-evloop.c \
      src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c -lm -lpthread -o .obj/test_aio_disk || return 1
    ./.obj/test_aio_disk || return 1
    $(reg_cc) -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -Isrc -Isrc/core \
      tests/net/test_aio_disk.c src/dyna-aio.c src/dyna-evloop.c \
      src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c -lm -lpthread -o .obj/test_aio_disk_tsan || return 1
    ./.obj/test_aio_disk_tsan ;;
  test-uring-sendfile)
    _docker_uring test-uring-sendfile tests/net/test_uring_sendfile.c test_uring_sendfile ;;
  test-uring-connect-offload)
    _docker_uring test-uring-connect-offload tests/net/test_aio_connect_offload.c test_uring_connect ;;
  test-uring-tick)
    _docker_uring test-uring-tick tests/net/test_aio_uring_timer.c test_uring_tick ;;
  test-uring-held)
    _docker_uring test-uring-held tests/net/test_uring_held.c test_uring_held -DURING_HELD_MAX=100000 -Wl,--wrap=malloc ;;
  test-uring-taskrun)
    if [ "$(uname -s)" != Linux ] || [ ! -f /usr/include/liburing.h ]; then
      echo "SKIP (not run here): test-uring-taskrun needs Linux with liburing headers (run tests/ctest/run.sh test-uring-taskrun on such a host or container) ALL-SKIP"
      return 0
    fi
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -DCONFIG_IO_URING -Isrc -Isrc/core \
      tests/net/test_aio_uring_taskrun.c src/dyna-evloop.c src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c \
      -lm -lpthread -luring -o .obj/test_aio_uring_taskrun || return 1
    ./.obj/test_aio_uring_taskrun ;;
  test-uring-one-enter)
    if [ "$(uname -s)" != Linux ] || [ ! -f /usr/include/liburing.h ]; then
      echo "SKIP (not run here): test-uring-one-enter needs Linux with liburing headers (run tests/ctest/run.sh test-uring-one-enter on such a host or container) ALL-SKIP"
      return 0
    fi
    mkdir -p .obj
    $(reg_cc) -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
      -std=gnu17 -D_GNU_SOURCE -DCONFIG_NATIVE_MODULES -DCONFIG_IO_URING -Isrc -Isrc/core \
      tests/net/test_aio_uring_one_enter.c src/dyna-evloop.c src/dyna-io.c src/core/dyn-pool.c src/core/dyn-timer.c src/cutils.c \
      -lm -lpthread -luring -o .obj/test_aio_uring_one_enter || return 1
    ./.obj/test_aio_uring_one_enter ;;
  test-inflate-stream)
    mkdir -p .obj
    printf "#include <zlib.h>\nint main(void){return 0;}\n" | $(reg_cc) -x c - -lz -o .obj/zlib_probe 2>/dev/null || { echo "SKIP: no zlib on this host ALL-SKIP"; return 0; }
    $(reg_cc) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
      -Wall -Wextra -Werror -std=gnu17 -Isrc/core tests/stream/test_inflate_stream_zlib.c src/core/dyn-inflate-stream.c src/core/dyn-hash.c $SIMD_SRCS -lz -lm \
      -o .obj/test_inflate_stream_zlib || return 1
    ./.obj/test_inflate_stream_zlib ;;
  test-crc32c-hw)
    mkdir -p .obj
    $(reg_cc) -O2 -std=gnu17 -Isrc/core -Isrc -Wall -Wextra \
      tests/crypto/test_crc32c_hw.c src/core/dyn-hash.c $SIMD_SRCS -lm \
      -o .obj/test_crc32c_hw || return 1
    ./.obj/test_crc32c_hw || return 1
    $(reg_cc) -O2 -std=gnu17 -Isrc/core -Isrc -Wall -Wextra "-DDYN_CRC32C_HW_MIN=((size_t)-1)" \
      tests/crypto/test_crc32c_hw.c src/core/dyn-hash.c $SIMD_SRCS -lm \
      -o .obj/test_crc32c_hw_slice8 || return 1
    ./.obj/test_crc32c_hw_slice8 || return 1
    if [ "$(uname -s)" = Darwin ] && [ "$(uname -m)" = arm64 ] && arch -x86_64 /usr/bin/true 2>/dev/null; then
      $(reg_cc) -arch x86_64 -O2 -std=gnu17 -Isrc/core -Isrc -Wall -Wextra \
        tests/crypto/test_crc32c_hw.c src/core/dyn-hash.c $SIMD_SRCS -lm \
        -o .obj/test_crc32c_hw_x86 || return 1
      arch -x86_64 ./.obj/test_crc32c_hw_x86
    fi ;;
  test-crc32c-race)
    mkdir -p .obj
    $(reg_cc) -O1 -g -std=gnu17 -fsanitize=thread -fno-omit-frame-pointer \
      -Isrc/core -Isrc -Wall -Wextra \
      tests/crypto/test_crc32c_race.c src/core/dyn-hash.c $SIMD_SRCS -lm \
      -o .obj/test_crc32c_race || return 1
    ./.obj/test_crc32c_race ;;
  test-xalloc)
    mkdir -p .obj
    $(reg_cc) -g -O1 -std=gnu17 -Wall -Wextra -Werror tests/core/test_xalloc.c -o .obj/test_xalloc || return 1
    ./.obj/test_xalloc ;;
  test-snappend)
    mkdir -p .obj
    $(reg_cc) -g -O1 -std=c17 -pedantic -Wall -Wextra -Werror -Wformat=2 tests/core/test_snappend.c -o .obj/test_snappend || return 1
    ./.obj/test_snappend ;;
  test-crc32-hw)
    mkdir -p .obj
    $(reg_cc) -O2 -std=gnu17 -Isrc/core -Isrc -Wall -Wextra \
      tests/crypto/test_crc32_hw.c src/core/dyn-hash.c $SIMD_SRCS -lm \
      -o .obj/test_crc32_hw || return 1
    ./.obj/test_crc32_hw || return 1
    $(reg_cc) -O2 -std=gnu17 -Isrc/core -Isrc -Wall -Wextra "-DDYN_CRC32C_HW_MIN=((size_t)-1)" \
      tests/crypto/test_crc32_hw.c src/core/dyn-hash.c $SIMD_SRCS -lm \
      -o .obj/test_crc32_hw_slice8 || return 1
    ./.obj/test_crc32_hw_slice8 || return 1
    if [ "$(uname -s)" = Darwin ] && [ "$(uname -m)" = arm64 ] && arch -x86_64 /usr/bin/true 2>/dev/null; then
      $(reg_cc) -arch x86_64 -O2 -std=gnu17 -Isrc/core -Isrc -Wall -Wextra \
        tests/crypto/test_crc32_hw.c src/core/dyn-hash.c $SIMD_SRCS -lm \
        -o .obj/test_crc32_hw_x86 || return 1
      arch -x86_64 ./.obj/test_crc32_hw_x86
    fi ;;
  test-crc32-race)
    mkdir -p .obj
    $(reg_cc) -O1 -g -std=gnu17 -fsanitize=thread -fno-omit-frame-pointer \
      -Isrc/core -Isrc -Wall -Wextra \
      tests/crypto/test_crc32_race.c src/core/dyn-hash.c $SIMD_SRCS -lm \
      -o .obj/test_crc32_race || return 1
    ./.obj/test_crc32_race ;;
  test-sha256-hw)
    mkdir -p .obj
    $(reg_cc) -O2 -std=gnu17 -Isrc/core -Isrc -Wall -Wextra \
      tests/crypto/test_sha256_hw.c src/core/dyn-hash.c $SIMD_SRCS -lm \
      -o .obj/test_sha256_hw || return 1
    $(reg_cc) -O2 -std=gnu17 -Isrc/core -Isrc -Wall -Wextra -DDYN_SHA256_NO_HW=1 \
      tests/crypto/test_sha256_hw.c src/core/dyn-hash.c $SIMD_SRCS -lm \
      -o .obj/test_sha256_sw || return 1
    echo "  hardware:"; ./.obj/test_sha256_hw || return 1
    echo "  scalar:  "; ./.obj/test_sha256_sw ;;
  test-aio-tls)
    # links the CONFIGURED engine (its recipe took the build config's CFLAGS,
    # NAT_MODULE_OBJS and libdynajs.a), so the objects must exist and be fresh
    [ -n "$ENG_LIB_OBJS" ] || { echo "FAIL: test-aio-tls needs the configured build objects"; return 1; }
    mkdir -p .obj
    local objs=""
    local o
    for o in $ENG_NAT_OBJS; do objs="$objs $OBJDIR/$o.o"; done
    # shellcheck disable=SC2086
    $ENG_CC -O1 -g $ENG_CFLAGS -Isrc -o .obj/test_aio_tls tests/net/test_aio_tls.c \
      $objs $ENG_LIBA $ENG_LDFLAGS $ENG_LIBS ${ENG_SQLITE_LIBS:-} || return 1
    ./.obj/test_aio_tls ;;
  test-webrtc-media-e2e)
    # W6 media origin: links the engine (minus the CLI/REPL entry objects) into tests/webrtc/webrtc_media_harness.c
    # and runs tests/webrtc/harness_media_e2e.js under it; SKIP when the build has no webrtc module
    [ -d "$OBJDIR/modules/webrtc" ] || { echo "SKIP: test-webrtc-media-e2e needs CONFIG_NATIVE_MODULE_WEBRTC ALL-SKIP"; exit 0; }
    local hobjs="" ho hskip=" $OBJDIR/dyna-cli.o $OBJDIR/dyna-repl.o "
    for ho in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case "$hskip" in *" $OBJDIR/$ho.o "*) continue ;; esac
      hobjs="$hobjs $OBJDIR/$ho.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS -Isrc $ENG_LDFLAGS $ENG_LDEXPORT -o "$OBJDIR/webrtc_media_harness" tests/webrtc/webrtc_media_harness.c $hobjs $ENG_LIBS || return 1
    rm -f .obj/.test-webrtc-media-e2e.bounded
    BOUNDED_RUN_MARKER=.obj/.test-webrtc-media-e2e.bounded ./tools/bounded-run.sh 180 60 test-webrtc-media-e2e -- "$OBJDIR/webrtc_media_harness" tests/webrtc/harness_media_e2e.js </dev/null ;;
  test-redis-final-sweep|test-postgres-final-sweep|test-dns-final-sweep|test-net-udp-grave|test-aio-echo|test-io-reactor)
    # links the engine minus the CLI/REPL entry objects, under the build config
    { [ -f "$OBJDIR/dyna-net.o" ] || [ -d "$OBJDIR/modules/net" ]; } || { echo "SKIP: $1 needs a CONFIG_NATIVE_MODULES=y build"; exit 1; }
    mkdir -p .obj
    local out exe srcs skip="" o bin   # skip MUST be initialized: set -u
    if [ "${1%-final-sweep}" != "$1" ]; then
      local fsm="${1#test-}"; fsm="${fsm%-final-sweep}"
      out="$OBJDIR/test_${fsm}_final_sweep"; srcs="tests/$fsm/test_${fsm}_final_sweep.c"; bin="$out"
    elif [ "$1" = test-aio-echo ] || [ "$1" = test-io-reactor ]; then
      out="$OBJDIR/$(printf '%s' "$1" | tr - _)"; srcs="$(_ctest_src "$(printf '%s' "$1" | tr - _)")"; bin="$out"
    else
      { [ -f "$OBJDIR/dyna-net-tcp.o" ] || [ -d "$OBJDIR/modules/net-tcp" ]; } || { echo "SKIP: test-net-udp-grave needs a CONFIG_NATIVE_MODULES=y build"; exit 1; }
      out="$OBJDIR/test_udp_grave_sweep"; srcs="tests/net/test_udp_grave_sweep.c"; bin="$out"
    fi
    objs=""
    for o in dyna-cli repl; do skip="$skip $OBJDIR/$o.o"; done
    for o in $ENG_LIB_OBJS $ENG_NAT_OBJS; do
      case " $skip " in *" $OBJDIR/$o.o "*) continue ;; esac
      objs="$objs $OBJDIR/$o.o"
    done
    # shellcheck disable=SC2086
    $ENG_CC $ENG_CFLAGS $ENG_LDFLAGS $ENG_LDEXPORT -o "$out" $srcs $objs $ENG_LIBS || return 1
    local marker=".obj/.${1}.bounded" leak=""
    [ "$1" = test-net-udp-grave ] && leak="ASAN_OPTIONS=detect_leaks=1 "
    rm -f .obj/."${1}".bounded
    # shellcheck disable=SC2086
    eval "${leak}BOUNDED_RUN_MARKER=$marker ./tools/bounded-run.sh 120 60 \"$1\" -- \"$bin\"" \
      > ".obj/${1}.out" 2>&1
    local rc=$?
    cat ".obj/${1}.out"
    if [ "$rc" -ne 0 ]; then
      if [ -f "$marker" ]; then
        rm -f "$marker"
        echo "TIMEOUT: $1 hit the external bound (exit $rc)"; exit "$rc"
      fi
      echo "FAIL: $1 exited $rc (a row failed, or a sanitizer reported -- see the rows above)"; exit 1
    fi
    rm -f "$marker"
    grep -q "fails=0" ".obj/${1}.out" || { echo "FAIL: $1 found a regression (see the rows above)"; exit 1; } ;;
  test-redis-fdchurn|test-postgres-fdchurn|test-net-udp-selfclose|test-net-teardown-churn|test-redis-teardown-churn|test-postgres-teardown-churn|test-dns-teardown-churn|test-net-eyeballs-churn)
    _require_native_bin
    case "$1" in
      test-redis-fdchurn|test-postgres-fdchurn)
        local fdm="${1#test-}"; fdm="${fdm%-fdchurn}"; local fdjs
        case "$fdm" in redis) fdjs=tests/redis/test_redis_redis_fdchurn.js ;; *) fdjs=tests/postgres/test_postgres_postgre_sql_fdchurn.js ;; esac
        mkdir -p .obj; rm -f .obj/.$1.bounded
        BOUNDED_RUN_MARKER=.obj/.$1.bounded ./tools/test-slot.sh -- \
          ./tools/bounded-run.sh 120 60 "$1" -- \
          env FDJS="$fdjs" sh -c 'ulimit -n 64; exec "$DYNAJS" "$FDJS"' \
          > .obj/$1.out 2>&1
        local rc=$?
        cat .obj/$1.out
        if [ "$rc" -ne 0 ] && [ -f .obj/.$1.bounded ]; then
          rm -f .obj/.$1.bounded
          echo "TIMEOUT: $1 hit the external bound (exit $rc)"; exit "$rc"
        fi
        rm -f .obj/.$1.bounded
        grep -q "errors=0" .obj/$1.out \
          || { echo "FAIL: descriptors leak across the cycle (or a cycle stalled -- see the watchdog diagnostic above)"; exit 1; } ;;
      test-net-udp-selfclose)
        ./tools/test-slot.sh -- "$DYNAJS" --test-hooks tests/net/test_net_udp_socket_selfclose.js | tee /dev/stderr | \
          grep -q "fails=0" || { echo "FAIL: UDPSocket self-close reads freed state (see the scenario above)"; exit 1; } ;;
      test-net-teardown-churn|test-redis-teardown-churn|test-postgres-teardown-churn|test-dns-teardown-churn)
        local tdm="${1#test-}"; tdm="${tdm%-teardown-churn}"; local tds
        case "$tdm" in net) tds=test_net_tcp_server_teardown_churn ;; redis) tds=test_redis_redis_teardown_churn ;; postgres) tds=test_postgres_postgre_sql_teardown_churn ;; dns) tds=test_dns_dns_resolver_teardown_churn ;; esac
        ./tools/test-slot.sh -- "$DYNAJS" "tests/$tdm/$tds.js" 25 > ".obj/$1.out" 2>&1
        local rc=$?
        cat ".obj/$1.out" >&2
        [ "$rc" -eq 0 ] && grep -qE "^$tds: [1-9][0-9]* passed, 0 failed" ".obj/$1.out" \
          || { echo "FAIL: a teardown path leaked, crashed, or exited through the wrong door (exit $rc)"; exit 1; } ;;
      test-net-eyeballs-churn)
        ( ulimit -n 64; ./tools/test-slot.sh -- "$DYNAJS" tests/net/test_net_connect_happy_eyeballs.js 120 ) | tee /dev/stderr | \
          grep -q "errors=0" || { echo "FAIL: the race loser leaks a descriptor"; exit 1; } ;;
    esac ;;
  test-term-raw-sigterm)
    _require_native_bin
    mkdir -p .obj
    local rtlib=""; [ "$(uname -s)" = Darwin ] || rtlib=-lutil
    $(reg_cc) -g -O1 -std=gnu17 -D_GNU_SOURCE -Wall -Wextra tests/sys/test_sys_raw_mode_sigterm.c $rtlib -o .obj/test_sys_raw_mode_sigterm || return 1
    ./tools/test-slot.sh -- ./.obj/test_sys_raw_mode_sigterm "$DYNAJS"; local rtrc=$?
    [ $rtrc -eq 77 ] && { echo "SKIP: no pty on this host ALL-SKIP"; return 0; }
    [ $rtrc -eq 0 ] || { echo "FAIL: SIGTERM in raw mode left the terminal raw, a child group alive, or the wrong death signal"; return 1; } ;;
  test-net-hooks-leak)
    # F34: the ASan engine with detect_leaks=1 on tests/http/test_http_app_worker_drain_hooks_leak.js (three Workers
    # fetch, then their runtimes and io reactors are torn down). Any LeakSanitizer report naming
    # dyn_net_on_drain is a FAIL, whatever the exit code; so is a run without the script's ok line.
    [ -x .obj-san/dynajs ] || { echo "SKIP: test-net-hooks-leak needs the ASan engine (./build.sh san) ALL-SKIP"; return 0; }
    local hlog=.obj/ctest/test-net-hooks-leak.out hrc
    ASAN_OPTIONS=detect_leaks=1 LSAN_OPTIONS=suppressions=tests/asan_suppressions.txt \
      ./tools/test-slot.sh -- ./.obj-san/dynajs tests/http/test_http_app_worker_drain_hooks_leak.js > "$hlog" 2>&1; hrc=$?
    cat "$hlog"
    if grep -q "LeakSanitizer has encountered a fatal error\|detect_leaks is not supported" "$hlog"; then
      echo "SKIP: LeakSanitizer cannot run here (see above) ALL-SKIP"; return 0
    fi
    if grep -q "dyn_net_on_drain" "$hlog"; then
      echo "FAIL: the io reactor drain-hook array leaks per Worker thread (LeakSanitizer report above)"; return 1
    fi
    grep -q "^test_http_app_worker_drain_hooks_leak: ok" "$hlog" && grep -q " 0 failed" "$hlog" || { echo "FAIL: test_http_app_worker_drain_hooks_leak exit $hrc"; return 1; }
    [ "$hrc" = 0 ] || { echo "FAIL: test_http_app_worker_drain_hooks_leak exit $hrc under ASan (see the report above)"; return 1; } ;;
  tsan-workers)
    # The old gate's g_tsan_workers: a ThreadSanitizer engine (.obj-tsan/dynajs) built from the exact
    # per-file commands of the last ./build.sh release (.obj/release/rules.mk, object dir swapped, plus
    # -fsanitize=thread), then three Workers fetching at once, four Workers plus main running dyna:webrtc peer connections, and dyna:ml's thread-per-call suites.
    # A data race is a FAIL whatever the exit code.
    mkdir -p .obj/ctest .obj-tsan
    echo 'int main(void){return 0;}' | $(reg_cc) -fsanitize=thread -x c -o .obj/ctest/tsan-probe - 2>/dev/null \
      || { echo "SKIP: $(reg_cc) cannot build -fsanitize=thread programs on this host ALL-SKIP"; return 0; }
    [ -f .obj/release/rules.mk ] && [ -f .obj/release/flags.env ] && [ -f .obj/repl_src.inc ] \
      || { echo "FAIL: tsan-workers derives its build from .obj/release: run ./build.sh release first"; return 1; }
    . .obj/release/flags.env
    sed -e 's|\.obj/release|.obj-tsan|g' -e 's| -MMD | -fsanitize=thread -MMD |' .obj/release/rules.mk > .obj-tsan/rules.mk.new
    grep -q -- ' -fsanitize=thread -MMD ' .obj-tsan/rules.mk.new || { echo "FAIL: tsan-workers could not add -fsanitize=thread to the release compile rules"; return 1; }
    { [ "$(cat .obj-tsan/.sig 2>/dev/null)" = "$(cat .obj/release/.sig)" ] && cmp -s .obj-tsan/rules.mk.new .obj-tsan/rules.mk; } || { rm -rf .obj-tsan; mkdir -p .obj-tsan; cp .obj/release/.sig .obj-tsan/.sig; sed -e 's|\.obj/release|.obj-tsan|g' -e 's| -MMD | -fsanitize=thread -MMD |' .obj/release/rules.mk > .obj-tsan/rules.mk.new; }
    mv .obj-tsan/rules.mk.new .obj-tsan/rules.mk
    make -s -j"$NCPU" -f .obj-tsan/rules.mk all > .obj-tsan/build.log 2>&1 || { tail -20 .obj-tsan/build.log; echo "FAIL: the ThreadSanitizer build failed"; return 1; }
    # shellcheck disable=SC2086
    $CC $LDF -fsanitize=thread -o .obj-tsan/dynajs .obj-tsan/src/dyna-cli.o .obj-tsan/src/dyna-repl.o \
      $(sed 's|\.obj/release/|.obj-tsan/|g' .obj/release/objs.list) $LIBS || { echo "FAIL: the ThreadSanitizer link failed"; return 1; }
    nm .obj-tsan/dynajs | grep -q __tsan_init || { echo "FAIL: .obj-tsan/dynajs carries no ThreadSanitizer instrumentation"; return 1; }
    local tlog=.obj-tsan/tsan-workers.log trc
    TSAN_OPTIONS="halt_on_error=0" ./.obj-tsan/dynajs tests/core/tsan_worker_fetch.js > "$tlog" 2>&1; trc=$?
    if grep -q "WARNING: ThreadSanitizer" "$tlog"; then
      echo "FAIL: data race(s) with Workers fetching concurrently (full report: $tlog)"
      grep "SUMMARY: ThreadSanitizer" "$tlog" | sort | uniq -c | head -8; return 1
    fi
    [ "$trc" = 0 ] && grep -q "^tsan_worker_fetch: ok" "$tlog" || { echo "FAIL: tests/core/tsan_worker_fetch.js exit $trc"; tail -6 "$tlog"; return 1; }
    echo "tsan: Workers fetching concurrently are race-free ($(grep '^tsan_worker_fetch' "$tlog"))"
    tlog=.obj-tsan/tsan-worker-webrtc.log
    TSAN_OPTIONS="halt_on_error=0" ./.obj-tsan/dynajs tests/webrtc/tsan_worker_webrtc.js > "$tlog" 2>&1; trc=$?
    if grep -q "WARNING: ThreadSanitizer" "$tlog"; then
      echo "FAIL: data race(s) with Workers running dyna:webrtc peer connections (full report: $tlog)"
      grep "SUMMARY: ThreadSanitizer" "$tlog" | sort | uniq -c | head -8; return 1
    fi
    [ "$trc" = 0 ] && grep -q "^tsan_worker_webrtc: ok" "$tlog" || { echo "FAIL: tests/webrtc/tsan_worker_webrtc.js exit $trc"; tail -6 "$tlog"; return 1; }
    echo "tsan: Workers running peer connections are race-free ($(grep '^tsan_worker_webrtc' "$tlog"))"
    tlog=.obj-tsan/tsan-file-async.log
    TSAN_OPTIONS="halt_on_error=0" ./.obj-tsan/dynajs tests/file/test_file_async_rw.js > "$tlog" 2>&1; trc=$?
    if grep -q "WARNING: ThreadSanitizer" "$tlog"; then
      echo "FAIL: data race(s) with dyna:file.async requests on the I/O pool (full report: $tlog)"
      grep "SUMMARY: ThreadSanitizer" "$tlog" | sort | uniq -c | head -8; return 1
    fi
    [ "$trc" = 0 ] && grep -q "^test_file_async_rw: [0-9]* checks, 0 failed" "$tlog" || { echo "FAIL: tests/file/test_file_async_rw.js exit $trc under TSan"; tail -6 "$tlog"; return 1; }
    echo "tsan: dyna:file.async pool requests race-free ($(grep "^test_file_async_rw" "$tlog"))"
    tlog=.obj-tsan/tsan-signal-handlers.log
    TSAN_OPTIONS="halt_on_error=0" ./.obj-tsan/dynajs tests/core/tsan_signal_handlers.js > "$tlog" 2>&1; trc=$?
    if grep -q "WARNING: ThreadSanitizer" "$tlog"; then
      echo "FAIL: ThreadSanitizer report inside a native signal handler (full report: $tlog)"
      grep "SUMMARY: ThreadSanitizer\|signal-unsafe" "$tlog" | sort | uniq -c | head -8; return 1
    fi
    [ "$trc" = 0 ] && grep -q "^tsan_signal_handlers: ok" "$tlog" || { echo "FAIL: tests/core/tsan_signal_handlers.js exit $trc under TSan"; tail -6 "$tlog"; return 1; }
    echo "tsan: native signal handlers are async-signal-safe ($(grep '^tsan_signal_handlers' "$tlog"))"
    # One process per suite: the old gate passed all four to one dynajs, which runs only the first.
    local mlf
    for mlf in tests/ml/test_ml_decision_tree_classifier_async.js tests/ml/test_ml_pipeline_async.js \
        tests/ml/test_ml_random_forest_classifier_async.js tests/ml/test_ml_thread_stats_async.js; do
      tlog=.obj-tsan/tsan-$(basename "$mlf" .js).log
      TSAN_OPTIONS="halt_on_error=0" ./.obj-tsan/dynajs "$mlf" > "$tlog" 2>&1; trc=$?
      if grep -q "WARNING: ThreadSanitizer\|SUMMARY: ThreadSanitizer" "$tlog"; then
        echo "FAIL: dyna:ml thread-per-call reported by ThreadSanitizer in $mlf (full report: $tlog)"
        grep "SUMMARY: ThreadSanitizer" "$tlog" | sort | uniq -c | head -8; return 1
      fi
      [ "$trc" = 0 ] && grep -q "^test_ml_async: [0-9]* passed, 0 failed" "$tlog" || { echo "FAIL: $mlf exit $trc under TSan"; tail -6 "$tlog"; return 1; }
      echo "tsan: $mlf race-free ($(grep '^test_ml_async' "$tlog"))"
    done ;;
  bench-core-tus)
    mkdir -p .obj
    $(reg_cc) -O2 -std=gnu17 -I src/core -I src -Wall -Wextra -Wno-unused-parameter \
      tests/core/bench_core.c $(core_lib_srcs ds) src/core/dyn-codec.c src/core/dyn-path.c \
      src/core/dyn-prng.c src/core/dyn-ac.c src/core/dyn-serial.c src/core/dyn-hash.c \
      src/core/dyn-mathx.c src/core/dyn-dict.c src/core/dyn-compress.c src/core/dyn-par.c src/core/dyn-pool.c \
      $SIMD_SRCS src/cutils.c -lm -lpthread -o .obj/bench_core || return 1
    ./.obj/bench_core ;;
  bench-ds-parr)
    mkdir -p .obj
    $(reg_cc) -O2 -DNDEBUG -std=gnu17 -Isrc/core -Itests/structures -Wall -Wextra -Wno-unused-function \
      tests/structures/bench_ds_parr.c -o .obj/bench_ds_parr || return 1
    ./.obj/bench_ds_parr "${BENCH_PARR_ARGS:-}" ;;
  bench-ac)
    mkdir -p .obj
    $(reg_cc) -O2 -std=gnu17 -Isrc/core -Wall -Wextra \
      tests/matcher/bench_ac.c src/core/dyn-ac.c -o .obj/bench_ac || return 1
    ./.obj/bench_ac ;;
  *)
    return 99 ;;
esac
}
now(){ printf '%s' "${EPOCHREALTIME:-$(date +%s)}"; }
isweep_sharded(){ ENG_CC=$ENG_CC NCPU=$NCPU ./tests/ctest/sweep-shards.sh "$@"; }
ctest_key(){
  case $1 in
    test-bc-census) printf '%s-%s-%s' "$CTEST_TREE" "$(bash tests/lib/tree-hash.sh --ext js,mjs tests)" "$(git --git-dir=test262/.git rev-parse HEAD 2>/dev/null | cut -c1-12)" ;;
    *) printf '%s' "$CTEST_TREE" ;;
  esac
}
ctk_setup(){
  local c f n
  CTK_ROOT=$ROOT CTK_SELF=$ROOT/tests/ctest/ctest-key.sh CTK_ORIG_PATH=$PATH
  CTK_SH=/opt/homebrew/bin/dash; [ -x "$CTK_SH" ] || CTK_SH=$(command -v dash || command -v sh)
  case $LOGDIR in /*) CTK_DEPS=$LOGDIR/deps CTK_WORK=$LOGDIR/ctk.$$ ;; *) CTK_DEPS=$ROOT/$LOGDIR/deps CTK_WORK=$ROOT/$LOGDIR/ctk.$$ ;; esac
  local stale
  for stale in "${CTK_WORK%.*}".*; do
    [ -d "$stale" ] && ! kill -0 "${stale##*.}" 2>/dev/null && rm -rf "$stale"
  done
  rm -rf "$CTK_WORK"; mkdir -p "$CTK_DEPS" "$CTK_WORK/shim" || return 1
  trap 'rm -rf "$CTK_WORK"' EXIT
  for c in clang gcc cc; do
    have "$c" || continue
    printf '#!%s\nexec "%s" "%s" cc %s "$@"\n' "$CTK_SH" "$CTK_SH" "$CTK_SELF" "$c" > "$CTK_WORK/shim/$c"; chmod +x "$CTK_WORK/shim/$c"
  done
  declare -f _c_regression_targets > "$CTK_WORK/recipes"
  for f in $(declare -F | awk '{print $3}'); do [ "$f" = _c_regression_targets ] || declare -f "$f"; done > "$CTK_WORK/funcs"
  for n in SIMD_SRCS DOCDB_CORE_SRCS ENG_CORE_LIBS SRC_DIR ENG_OBJ ENG_BUILD DYNAJS; do printf '%s=%s\n' "$n" "${!n//$'\n'/ }"; done > "$CTK_WORK/globals"
  CTK_TOOL="$( { read -r c _ <<< "$(reg_cc)"; "$c" --version; uname -sm; } 2>&1 | tr '\n\t' '  ')"
  CTK_JS=$( { bash tests/lib/tree-hash.sh tests tools third_party/ui 2>/dev/null; shasum ./dynajs ./.obj-san/dynajs 2>/dev/null; } | shasum | cut -c1-12)
  export CTK_ROOT CTK_SELF CTK_ORIG_PATH CTK_SH CTK_DEPS CTK_WORK CTK_TOOL CTK_JS
  "$CTK_SH" "$CTK_SELF" closure "$@"
}
ctk_key(){
  local fk=${CTK_FKEY:-}
  if [ -z "$fk" ] && [ -n "${CTK_MARK:-}" ] && [ "$ENG_BUILD" = san ] && [ "${CTEST_UNITS:-1}" = 1 ] && ctk_borrow "$1"; then fk=$1; fi
  printf "%s\t%s\n" "$1" "$2" | CTK_FKEY=$fk "$CTK_SH" "$CTK_SELF" keys | cut -f2
}
ctk_cov_build(){
  [ -f "$CTK_WORK/cov.done" ] && return 0
  until mkdir "$CTK_WORK/cov.lock" 2>/dev/null; do sleep 0.2; done
  local rc=0
  if [ ! -f "$CTK_WORK/cov.done" ]; then ./dynajs tools/coverage-map.js build > "$LOGDIR/coverage-build.log" 2>&1 && : > "$CTK_WORK/cov.done" || rc=1; fi
  rmdir "$CTK_WORK/cov.lock"
  return $rc
}
ctk_outputs(){
  local o
  while IFS= read -r o; do
    o=${o//\/.\//\/}
    case $o in "$ROOT"/.obj/release/*|"$ROOT"/.obj-san/*|"$ROOT"/.obj/ctest-*-cov/*) ;; "$ROOT"/.obj/*|"$ROOT"/tests/*.so) printf '%s\n' "$o" ;; esac
  done < <(sort -u "$1" 2>/dev/null)
}
ctk_measure(){
  local t=$1 pd=$CTK_WORK/$1.prof
  grep -q '^J' "$CTK_DEPS/$t.rec" 2>/dev/null && return 1
  [ -f "$CTK_DEPS/$t.rec" ] || return 1
  if ! on_list "$t" "$ENG_CTX_TARGETS" && grep -q '^O' "$CTK_DEPS/$t.rec"; then return 1; fi
  ctk_cov_build || return 1
  mkdir -p "$pd"
  local keep=$CTK_WORK/$t.keep o f i=0
  mkdir -p "$keep"; : > "$keep/list"
  while IFS= read -r o; do
    for f in "$o" "$o.ctk" "$o.dSYM"; do
      [ -e "$f" ] || continue
      i=$((i+1)); cp -Rp "$f" "$keep/$i" || return 1
      printf '%s\t%s\n' "$i" "$f" >> "$keep/list"
    done
  done < <(ctk_outputs "$CTK_WORK/$t.built")
  ( export CTK_OUTPUTS="$CTK_WORK/$t.outputs" CTK_COV=1 CTK_RAW="$CTK_WORK/$t.covraw" PATH="$CTK_WORK/shim:$PATH" LLVM_PROFILE_FILE="$pd/%c%8m.profraw"
    export CTEST_CASE_DIR="$CTK_WORK/$t.cases" CTEST_CASE_KEY=
    : > "$CTK_RAW"
    ENG_OBJ=.obj/cov DYNAJS=./.obj/cov/dynajs
    if on_list "$t" "$ENG_CTX_TARGETS"; then eng_ctx "$t" || exit 1; fi
    _c_regression_targets "$t" ) > "$LOGDIR/$t.units.log" 2>&1
  local rc=$?
  while IFS= read -r o; do rm -rf -- "$o" "$o.ctk" "$o.dSYM"; done < <(ctk_outputs "$CTK_WORK/$t.outputs")
  while IFS=$'\t' read -r i f; do rm -rf -- "$f"; mv "$keep/$i" "$f" || return 1; done < "$keep/list"
  [ $rc = 0 ] || return 1
  if cat "$CTK_WORK/$t.covraw".cc.* 2>/dev/null | grep -qE '^O	\.obj/(release|obj-san)/|libdynajs'; then return 1; fi
  ./dynajs tools/coverage-map.js covered "$pd" "$CTK_DEPS/$t.names" >> "$LOGDIR/$t.units.log" 2>&1
}
ctk_borrow(){
  local t=$1 from=${CTEST_BORROW_LOGDIR:-.obj/ctest} k files
  [ -f "$from/deps/$t.names" ] || return 1
  k=$(env -u LSAN_OPTIONS -u ASAN_OPTIONS -u UBSAN_OPTIONS -u CTEST_RUN_ID -u DEV_BUILD_J -u ENG_OBJ -u ENG_BUILD -u DYNAJS -u LOGDIR CTEST_LOGDIR="$from" bash tests/ctest/run.sh --key "$t" 2>> "$LOGDIR/$t.units.log" | cut -f2)
  case $k in k4-*) ;; *) return 1 ;; esac
  files=$(grep -rlE "__SANITIZE_|(address|thread|undefined_behavior)_sanitizer" src tests --include="*.c" --include="*.h" | sort) || return 1
  ./dynajs tools/coverage-map.js units $files > "$CTK_WORK/$t.sanunits" 2>> "$LOGDIR/$t.units.log" || return 1
  [ -s "$CTK_WORK/$t.sanunits" ] || return 1
  sort -u "$from/deps/$t.names" "$CTK_WORK/$t.sanunits" > "$CTK_DEPS/$t.names"
}
ctk_passed(){
  grep -qE "^$1	PASS	$2	" "$LOGDIR/keyv2.tsv" 2>/dev/null && return 0
  [ "$2" = "$3" ] && grep -qE "^$1	PASS	$3	" "$LOGDIR/ledger.tsv" 2>/dev/null
}
ctk_trace(){
  export CTK_RAW="$CTK_WORK/$1.raw" CTK_MARK="$CTK_WORK/$1.mark" PATH="$CTK_WORK/shim:$PATH"
  : > "$CTK_RAW"; : > "$CTK_MARK"
}
one(){
  local t=$1 s rc key; key=$(ctest_key "$t")
  local k2="" would=0 use=$key lf=$LOGDIR/ledger.tsv note=""
  if [ -n "${CTEST_KEY_V2:-}" ]; then
    k2=$(ctk_key "$t" "$key"); [ -n "$k2" ] || k2=$key; ctk_passed "$t" "$k2" "$key" && would=1
    note="  key2=$k2 key2-skips=$would"
    if [ "$CTEST_KEY_V2" = on ]; then use=$k2; [ "$k2" = "$key" ] || lf=$LOGDIR/keyv2.tsv; fi
  fi
  if [ -z "${CTEST_FRESH:-}" ] && grep -qE "^$t	PASS	$use	" "$lf" 2>/dev/null; then
    local ns; ns=$(awk -F'\t' -v t="$t" -v k="$use" '$1 == t && $2 == "PASS" && $3 == k { n = $6 } END { print n }' "$lf")
    if [ -z "$ns" ]; then ns='?'; [ -f "$LOGDIR/$t.log" ] && read -r ns _ < <(bash tools/run-suite.sh --skips "$LOGDIR/$t.log"); fi
    local tail=""; [ "$ns" = 0 ] || tail="  skipped-parts=$ns"
    printf '%s %-5s %-28s %6s  (passed on key %s; CTEST_FRESH=1 reruns)%s%s\n' "$(date +%T)" CACHE "$t" "-" "$use" "$tail" "$note"; dlog "$CTEST_MODE" CACHE "$t"; return 0
  fi
  dlog "$CTEST_MODE" START "$t"
  s=$(now)
  printf '== %s START %s\n' "$(date '+%F %T')" "$t" > "$LOGDIR/$t.log"
  ( CTEST_CASE_KEY=$key; [ "$use" = "$key" ] || CTEST_CASE_KEY="$key+$use"
    case $LOGDIR in (/*) CTEST_CASE_DIR=$LOGDIR/cases ;; (*) CTEST_CASE_DIR=$ROOT/$LOGDIR/cases ;; esac
    export CTEST_CASE_KEY CTEST_CASE_DIR
    [ -z "${CTEST_KEY_V2:-}" ] || { ctk_trace "$t"; export CTK_OUTPUTS="$CTK_WORK/$t.built"; : > "$CTK_OUTPUTS"; }
    if on_list "$t" "$ENG_CTX_TARGETS"; then eng_ctx "$t" || exit 1; fi
    _c_regression_targets "$t" ) >> "$LOGDIR/$t.log" 2>&1
  rc=$?
  local v=PASS; [ $rc -eq 0 ] || v=FAIL; [ $rc -eq 99 ] && v=UNKNOWN
  local ns=0 whole=0
  read -r ns whole < <(bash tools/run-suite.sh --skips "$LOGDIR/$t.log")
  [ $rc -eq 0 ] && [ "$whole" = 1 ] && v=SKIP
  local why=""
  if [ $v = SKIP ]; then why="  $(grep -m1 'ALL-SKIP' "$LOGDIR/$t.log")"
  elif [ $v != PASS ]; then why="  $(grep -m1 '^SKIP\|^FAIL\|^TIMEOUT' "$LOGDIR/$t.log" || tail -1 "$LOGDIR/$t.log")"
  elif [ "$ns" != 0 ]; then why="  skipped-parts=$ns"; fi
  local sc; sc=$(sed -n 's/^sweep-cases: all shards: //p' "$LOGDIR/$t.log" | tail -1)
  [ -z "$sc" ] || why="$why  $sc"
  local secs; secs=$(awk -v a="$(now)" -v b="$s" 'BEGIN{printf "%.1f", a-b}')
  local lv=$v; [ $v = PASS ] && grep -q '^SKIP' "$LOGDIR/$t.log" && lv=PART
  printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$t" "$lv" "$key" "$secs" "$(date +%FT%T)" "$ns" >> "$LOGDIR/ledger.tsv"
  if [ -n "${CTEST_KEY_V2:-}" ]; then
    local k2run=$k2
    if [ $lv = PASS ]; then
      CTK_RAW=$CTK_WORK/$t.raw CTK_MARK=$CTK_WORK/$t.mark "$CTK_SH" "$CTK_SELF" record "$t"
      local fk=""
      if [ "$ENG_BUILD" = release ] && [ "${CTEST_UNITS:-1}" = 1 ] && [ "${secs%.*}" -le "${CTEST_UNITS_MAX:-600}" ]; then
        if ctk_measure "$t"; then fk=$t; note="$note  functions=$(grep -c . < "$CTK_DEPS/$t.names")"; fi
      fi
      k2run=$(CTK_FKEY=$fk CTK_MARK=$CTK_WORK/$t.mark ctk_key "$t" "$key")
      case $k2run in gone-*|'') k2run=- ;; esac
    fi
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$t" "$lv" "$k2run" "$secs" "$(date +%FT%T)" "$ns" "$key" "$would" >> "$LOGDIR/keyv2.tsv"
    note="  key2=$k2run key2-skips=$would$(case $note in *functions=*) echo "  functions=${note##*functions=}" ;; esac)"
    if [ "$would" = 1 ] && [ $v = FAIL ]; then note="$note  KEY2-HOLE"; dlog "$CTEST_MODE" KEY2-HOLE "$t"; fi
  fi
  printf '== %s END %s %s %ss\n' "$(date '+%F %T')" "$t" "$v" "$secs" >> "$LOGDIR/$t.log"
  dlog "$CTEST_MODE" END "$t" "$v" "${secs}s"
  printf '%s %-5s %-28s %6.1fs%s%s\n' "$(date +%T)" "$v" "$t" "$secs" "$why" "$note"
  [ $rc -eq 0 ]
}
build_so(){
  local n ld="" lds
  eng_ctx so || return 1
  [ "$(uname -s)" = Darwin ] && ld="-undefined dynamic_lookup"
  lds=$(printf '%s' "$LDF" | sed 's/-Wl,-pie//g; s/ -pie//g')
  for n in bjson park_sweep; do
    $CC $CF -Wno-missing-prototypes -fPIC -DJS_SHARED_LIBRARY -c "tests/core/$n.c" -o ".obj/ctest/$n.pic.o" || return 1
    $CC $lds -shared $ld -o "tests/$n.so" ".obj/ctest/$n.pic.o" || return 1
    echo "built tests/$n.so"
  done
}
mkdir -p .obj/ctest "$LOGDIR"
case "${1:-}" in
  list)
    # interrupt, forced-OOM and churn probes are listed apart: memory faults belong to the sanitizer and analyzer lanes
    for t in $TARGETS; do
      case $t in *-isweep|*-oomsweep|*-oom|*-oom-*|test-oom-*|*-alloc-fault|*churn|*initfail*) k=probes ;; *) k= ;; esac
      [ "$k" = "${2:-}" ] && printf '%s\n' "$t"
    done
    exit 0 ;;
  so) build_so; exit $? ;;
esac
[ $# -gt 0 ] || { echo "ctest: name the targets to run (tests/ctest/run.sh [--san] NAME...; list shows them); there is no default set" >&2; exit 2; }
for a in "$@"; do [ "$a" != all ] || { echo "ctest: 'all' is not accepted; name the targets" >&2; exit 2; }; done
CTEST_TREE=$(bash tests/lib/tree-hash.sh src build.sh tests/lib tests/ctest tests/ds-standalone tests/asan_suppressions.txt $(bash tests/lib/ctest-js-deps.sh) tests/corpus tests/test-data.tsv tests/crypto/blake3_official_vectors.json --ext c,h tests)
export ROOT SRC_DIR NCPU ENG_CORE_LIBS DOCDB_CORE_SRCS SIMD_SRCS CTEST_TREE
CTEST_KEY_V2=${CTEST_KEY_V2-on}
case ${CTEST_KEY_V2:-} in ''|shadow|on) ;; *) echo "ctest: CTEST_KEY_V2 is shadow or on, not '$CTEST_KEY_V2'" >&2; exit 2 ;; esac
if [ -n "${CTEST_KEY_V2:-}" ]; then export CTEST_KEY_V2; ctk_setup "$@" || die "ctest-key setup"; fi
if [ -n "$KEY_ONLY" ]; then
  [ -n "${CTEST_KEY_V2:-}" ] || { for t in "$@"; do printf '%s\t%s\n' "$t" "$(ctest_key "$t")"; done; exit 0; }
  for t in "$@"; do printf '%s\t%s\n' "$t" "$(ctest_key "$t")"; done > "$CTK_WORK/v1"
  "$CTK_SH" "$CTK_SELF" keys < "$CTK_WORK/v1" > "$CTK_WORK/v2" || exit 1
  awk -F'\t' -v on="$CTEST_KEY_V2" 'FILENAME == ARGV[1] { v1[$1] = $2; next } { print $1 "\t" (on == "on" ? $2 "\t" v1[$1] : v1[$1] "\t" $2) }' "$CTK_WORK/v1" "$CTK_WORK/v2"
  exit 0
fi
DYNA_LOG=${DYNA_LOG:-$PWD/.agent-work/test.log}; CTEST_MODE=ctest; [ "$LOGDIR" = .obj/ctest-san ] && CTEST_MODE=ctest-san
export DYNA_LOG CTEST_MODE
CTEST_CASE_CALLER=$(awk 'BEGIN { for (k in ENVIRON) if (k ~ /^(ISWEEP_(ONLY|N|MAX|NOFORK|NO_OOM|OOM_ONLY)|OOM_(N|POINTS))$/) print k }' | LC_ALL=C sort | tr '\n' ' ')
export CTEST_CASE_CALLER
dlog(){ local t=$EPOCHREALTIME IFS=$'\t'; local u=${t#*.}; printf '%(%F %T)T.%s\t%s\n' "${t%.*}" "${u:0:3}" "$*" >> "$DYNA_LOG"; }
export -f dlog
dlog "$CTEST_MODE" RUN "$# targets" "P=${P:-$NCPU}" "tree $CTEST_TREE"
SUMMARY=$LOGDIR/summary.$$.txt
CTEST_FNS=$(mktemp .obj/ctest/fns.XXXXXX) && declare -f > "$CTEST_FNS" || die "cannot write the worker functions"
export CTEST_FNS
printf '%s\n' "$@" | xargs -P "${P:-$NCPU}" -I{} bash -c '. "$CTEST_FNS" && one "$1"' _ {} | tee "$SUMMARY"
grep -qvE '^[0-9:]{8} (PASS|SKIP|CACHE) ' "$SUMMARY"; bad=$?
awk -v now="$(date +%T)" '
  $1 !~ /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]$/ { next }
  { n++ }
  $2 == "SKIP" { s++; next }
  $2 != "PASS" && $2 != "CACHE" { f++; next }
  { p++; if ($2 == "CACHE") c++ }
  match($0, /skipped-parts=[0-9?]+/) { v = substr($0, RSTART + 14, RLENGTH - 14); if (v == "?") u++; else if (v + 0) { k += v; m++ } }
  END {
    printf "%s TOTAL %d targets: %d passed (%d of them cached), %d SKIPPED (not passes), %d failed; %d skipped parts in %d passed targets", now, n, p, c, s, f, k, m
    if (u) printf "; %d cached with skip count unknown", u
    printf "\n" }' "$SUMMARY"
mv -f "$SUMMARY" "$LOGDIR/summary.txt"
rm -f "$CTEST_FNS"
[ $bad -ne 0 ]
