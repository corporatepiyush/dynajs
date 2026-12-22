#!/usr/bin/env bash
# Run dynascript's test battery on Linux under glibc (Debian), musl (Alpine),
# and emulated amd64 (qemu-x86_64) -- against CACHED toolchain images, so a run
# pays no package installs and creates no images.
#
# The toolchain lives in three cached images built from docker/Dockerfile
# (targets `deps` and `deps-musl`, one per platform), built ONCE when missing
# and reused from then on -- the docker/linux.sh pattern. The test runs are
# EPHEMERAL (--rm) containers over a copied tree, and .obj lives in PERSISTENT
# volumes keyed by platform, so a repeat run only recompiles what changed
# (measured ~5 min fresh vs ~12 s warm on the amd64 side).
#
#   docker/build-and-test.sh            the three portability legs, concurrently
#   docker/build-and-test.sh glibc      one leg
#   docker/build-and-test.sh gcc uring  the strict-GCC legs (see below)
#   DOCKER_SCOPE="tests/net tests/http" DOCKER_CTEST="test-udp-batch" docker/build-and-test.sh glibc
#                                       scoped: only those suite dirs and ctest entries, no blackbox run
#                                       (a change is proved on the suites it touches, never the full corpus)
#
# Legs:  glibc musl amd64   clang, unhardened flags, the wide portability sweep
#        gcc                GCC with the full hardening + -Werror policy the
#                           native build uses, epoll backend + TLS, every suite
#        uring              the same policy on the io_uring backend + TLS
# The source under test is the WORKING TREE (tracked files plus untracked ones
# that are not ignored), so a change can be proved on Linux before it is
# committed; DOCKER_SRC=head tests the committed tree instead.
#
# The legs are independent (own container, own .obj volume), so they fan out in
# parallel, with the VM's cores split across them. amd64 runs under qemu
# emulation and is slow by construction. Exits non-zero if any leg fails.
set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$PWD

JOBS=${JOBS:-$(docker info --format '{{.NCPU}}' 2>/dev/null || echo 4)}
# the portability legs build with GCC (the newest, see docker/Dockerfile) and warnings left as warnings; the amd64 leg builds with
# clang (-Wdouble-promotion trips on the x86 SIMD sources under qemu) so the clang front end stays covered. The gcc and uring
# legs keep the -Werror policy the native build uses.
B="CC=gcc WERROR=0"
BC="CC=clang WERROR=0"

# A cached image is reused only while its recipe is unchanged: the Dockerfile and the scripts
# it COPYs are hashed into the dynajs.recipe label, and a mismatch rebuilds. Reusing by tag
# alone kept serving an image whose SQLite or OpenSSL the build now refuses.
recipe_hash() { cat "$ROOT/docker/Dockerfile" "$ROOT/docker/build-sqlite.sh" | cksum | tr -d ' '; }
ensure_image() {
    local tag=$1 target=$2 plat=() want have
    [ -n "${3:-}" ] && plat=(--platform "$3")
    want=$(recipe_hash)
    have=$(docker image inspect -f '{{index .Config.Labels "dynajs.recipe"}}' "$tag" 2>/dev/null || true)
    [ "$have" = "$want" ] && return 0
    echo "building cached toolchain image $tag (recipe ${have:-absent} -> $want)..." >&2
    local iid; iid=$(mktemp)
    docker build --load "${plat[@]}" --target "$target" --label "dynajs.recipe=$want" -f "$ROOT/docker/Dockerfile" \
        --iidfile "$iid" -t "$tag" "$ROOT" >/dev/null || { rm -f "$iid"; return 1; }
    # podman resolves a short name to localhost/<name> first, so an older image there shadows the new one
    if docker image inspect "localhost/$tag" >/dev/null 2>&1; then docker tag "$(cat "$iid")" "localhost/$tag" || return 1; fi
    rm -f "$iid"
    have=$(docker image inspect -f '{{index .Config.Labels "dynajs.recipe"}}' "$tag" 2>/dev/null || true)
    [ "$have" = "$want" ] || { echo "$tag still resolves to recipe ${have:-absent}, not $want" >&2; return 1; }
}

ARCHIVE=""
# The emulated x86-64 leg wants a Haswell (the AVX2 tier). A qemu older than
# 7.2 cannot emulate AVX/AVX2/FMA: it drops those bits and prints "TCG doesn't
# support requested feature" on the stderr of EVERY process, which corrupts any
# test that reads a child's output. On such a host use `max` -- the same
# effective feature set (SSE4.2 tier), silently -- and say that the AVX2 tier
# is NOT exercised by this leg here.
amd64_cpu_model() {
    if docker run --rm --pull=never --platform linux/amd64 -e QEMU_CPU=Haswell \
            dynajs:deps-amd64 true 2>&1 | grep -q "TCG doesn't support requested feature"; then
        echo "   (this host's qemu cannot emulate AVX2: x86-64 leg runs the SSE4.2 tier only)" >&2
        echo max
    else
        echo Haswell
    fi
}

# Two sandboxes can each deny io_uring on a kernel that supports it: the
# runtime's seccomp profile, and SELinux on hosts that enforce it (Fedora
# CoreOS, i.e. a podman machine: queue_init fails with EACCES). Both are lifted
# for the legs; label=disable is a no-op where SELinux is absent.
# io_uring charges ring memory to the uid (summed over every process of it, in every container on the
# VM) against the caller's RLIMIT_MEMLOCK, so the VM default (8 MiB) let parallel suites starve each
# other ("the io reactor could not be created"). The legs run unlimited; test_uring_memlock lowers
# its own child to 8 MiB under a uid of its own.
# DYNA_COMPAT_ONLY=1: the legs check compatibility, not speed (CLAUDE.md rule 13); tests/lib/perf.js turns
# every perfCheck into a SKIP line here, so cost ratios are asserted on the host only.
run_leg() {
    local name=$1 tag=$2 vol=$3 script=$4; shift 4
    echo "=============================================================="
    echo ">> testing dynascript on ${name}"
    echo "=============================================================="
    docker volume inspect "$vol" >/dev/null 2>&1 || docker volume create "$vol" >/dev/null
    ARCHIVE="$SHARED_ARCHIVE"
    echo "   (source archive: $(du -h "$ARCHIVE" | cut -f1), taken once for every leg)"
    if docker run --rm --init --pull=never "$@" \
        --security-opt seccomp=unconfined --security-opt label=disable \
        --cpus "$LEG_JOBS" --memory 12g --tmpfs /tmp:exec,size=4g --ulimit memlock=-1:-1 \
        -e "JOBS=$LEG_JOBS" -e "B=$B" -e "BC=$BC" -e DYNA_COMPAT_ONLY=1 -e "RUN_SUITE_DB_SLOTS=${RUN_SUITE_DB_SLOTS:-4}" \
        -e "DOCKER_SCOPE=${DOCKER_SCOPE:-}" -e "DOCKER_CTEST=${DOCKER_CTEST:-}" \
        -v "$vol:/work/.obj" -v "$ARCHIVE:/tmp/src.tar:ro" -v "$script:/tmp/leg.sh:ro" \
        -v "$TMP/lib.sh:/tmp/lib.sh:ro" \
        -w /work "$tag" sh -c '
            set -e
            tar -C /work -xf /tmp/src.tar
            exec sh /tmp/leg.sh'; then
        echo ">> ${name}: PASS"
        return 0
    else
        echo ">> ${name}: FAIL"
        return 1
    fi
}

SCRATCH="${HOME}/.cache/dynajs-docker"
mkdir -p "$SCRATCH"
TMP="$(mktemp -d "$SCRATCH/run.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

# A compiler that dies under emulation (qemu makes gcc/clang segfault on a
# random file now and then) is retried; a real diagnostic is not.
cat > "$TMP/lib.sh" <<'EOF'
build_retry() {
    local try
    for try in 1 2 3 4 5; do
        if env J="$JOBS" "$@" ./build.sh release > /tmp/build.log 2>&1; then tail -1 /tmp/build.log; return 0; fi
        if grep -E "error: " /tmp/build.log >/dev/null \
           || ! grep -E "internal compiler error|Segmentation fault|rc=139|rc=4\)" /tmp/build.log >/dev/null; then
            cat /tmp/build.log; return 1
        fi
        echo "   (the compiler crashed under emulation; retry $try)"
    done
    cat /tmp/build.log; return 1
}
# The suites must run the binary the leg built: pin_built records the flags signature and the binary
# checksum after the build, check_tested fails if either moved.
pin_built() {
    PIN_SIG=$(cat .obj/release/.sig 2>/dev/null) || { echo "pin_built: no .obj/release/.sig after the build"; return 1; }
    PIN_BIN=$(cksum < ./dynajs)
    echo "built config:  $PIN_SIG"
}
check_tested() {
    local sig bin
    sig=$(cat .obj/release/.sig 2>/dev/null || echo "(missing)")
    bin=$(cksum < ./dynajs 2>/dev/null || echo "(missing)")
    echo "tested config: $sig"
    if [ "$sig" != "$PIN_SIG" ] || [ "$bin" != "$PIN_BIN" ]; then
        echo "FAIL: the suites ran a different binary than the leg built (config or ./dynajs changed after $1)"
        return 1
    fi
}
# JS suites (tests/suites.sh [DIR...]), with the native fixtures they load built for this platform first.
suites() {
    tests/ctest/run.sh so >/dev/null || { echo "FAIL: tests/ctest/run.sh so"; return 1; }
    if [ -n "${DOCKER_SCOPE:-}" ]; then set -- $DOCKER_SCOPE; echo "scoped suites: $*"; fi
    RUN_SUITE_DB_SLOTS=${RUN_SUITE_DB_SLOTS:-4} DYNA_TEST_SERVICES_REQUIRED=${DYNA_TEST_SERVICES_REQUIRED-} DEV_JOBS="$JOBS" tools/run-tests-parallel.sh $(tests/suites.sh "$@")
}
# The blackbox run and ctest: everything by default; under DOCKER_SCOPE only the ctest entries in DOCKER_CTEST.
extras() {
    if [ -n "${DOCKER_SCOPE:-}" ]; then
        [ -z "${DOCKER_CTEST:-}" ] || tests/ctest/run.sh $DOCKER_CTEST
        return
    fi
    [ "${1:-}" = noblackbox ] || sh tests/blackbox/run.sh ./dynajs
    if [ "${1:-}" != noctest ]; then
        if [ -n "${2:-}" ]; then tests/ctest/run.sh $2
        elif [ -n "${DOCKER_CTEST:-}" ]; then tests/ctest/run.sh $DOCKER_CTEST
        else tests/ctest/run.sh $(tests/ctest/run.sh list); fi
    fi
}
# The probed hardening took effect in the linked binary: full RELRO, no executable stack, stack protector, fortify.
hardened() {
    readelf -lW ./dynajs | grep GNU_RELRO >/dev/null || { echo "FAIL hardening: no GNU_RELRO segment"; return 1; }
    readelf -dW ./dynajs | grep -E "BIND_NOW|FLAGS.*NOW" >/dev/null || { echo "FAIL hardening: not BIND_NOW (partial RELRO)"; return 1; }
    if readelf -lW ./dynajs | grep GNU_STACK | grep RWE >/dev/null; then echo "FAIL hardening: executable stack"; return 1; fi
    readelf -sW --dyn-syms ./dynajs | grep __stack_chk_fail >/dev/null || { echo "FAIL hardening: no stack protector"; return 1; }
    readelf -sW --dyn-syms ./dynajs | grep -E "__[a-z0-9]+_chk" | grep -v __stack_chk >/dev/null || { echo "FAIL hardening: no _FORTIFY_SOURCE calls"; return 1; }
    echo "hardening: RELRO+BIND_NOW, NX stack, stack protector, fortify"
}
EOF

cat > "$TMP/gcc.sh" <<'EOF'
set -e
. /tmp/lib.sh
build_retry CC=gcc
pin_built
hardened
suites
extras
check_tested "the gcc leg"
EOF

cat > "$TMP/uring.sh" <<'EOF'
set -e
. /tmp/lib.sh
build_retry CC=gcc IO_URING=1
pin_built
suites tests/net tests/http tests/scrape tests/tls tests/oauth2 tests/sys tests/bytes tests/encoding tests/crypto
if [ -n "${DOCKER_SCOPE:-}" ]; then extras; else tests/ctest/run.sh test-aio-tls test-aio-echo test-uring-taskrun; fi
check_tested "the uring leg"
EOF

cat > "$TMP/glibc.sh" <<'EOF'
set -e
. /tmp/lib.sh
build_retry $B
pin_built
suites
extras
check_tested "the glibc leg"
EOF

cat > "$TMP/musl.sh" <<'EOF'
set -e
. /tmp/lib.sh
build_retry $B
pin_built
suites
extras noctest
check_tested "the musl leg"
EOF

cat > "$TMP/amd64.sh" <<'EOF'
set -e
. /tmp/lib.sh
build_retry $BC "EXTRA_LDFLAGS=$LDFLAGS"
pin_built
printf '#include "core/dyn-simdk.h"\n#include <stdio.h>\nint main(void){simd_init();unsigned long long c=cpu_features();printf("SIMD caps=0x%%llx  SSE42=%%d AVX2=%%d AVX512=%%d NEON=%%d\\n",c,!!(c&CPU_SSE42),!!(c&CPU_AVX2),!!(c&CPU_AVX512F),!!(c&CPU_NEON));return 0;}' > /tmp/caps.c
S=.obj/release/src
clang -O2 -Isrc /tmp/caps.c $S/core/simdk/simdk-core.o $S/core/simdk/simdk-scalar.o \
      $S/core/simdk/simdk-sse42.o $S/core/simdk/simdk-avx2.o $S/core/simdk/simdk-avx512.o \
      $S/core/simdk/simdk-neon.o $S/core/simdk/simdk-sve.o $S/core/simdk/simdk-i8.o $S/core/simdk/simdk-ai.o $LDFLAGS -lpthread -lm -o /tmp/caps
echo "=== x86 SIMD dispatch under qemu ==="
/tmp/caps
echo "=== x86-64 vectorization audit (baseline, no -march) ==="
for f in src/modules/ml/ml-*.c; do bash tools/vecaudit.sh "$f"; done | sort -t= -k2 -rn | head -16
echo "--- libm calls per function (a call in a loop body blocks the vectoriser) ---"
for f in src/modules/ml/ml-*.c; do bash tools/libm-in-loops.sh "$f"; done
suites
tests/ctest/run.sh test-crc32c-hw test-sha256-hw test-simd-x86
check_tested "the amd64 suites"
./dynajs tests/ml/test_ml_fn_spec.js
build_retry $BC "EXTRA_LDFLAGS=$LDFLAGS" EXTRA_CFLAGS=-DDYN_ML_NO_SIMD >/dev/null
echo "=== dyna:ml scalar (NO_SIMD) check on x86-64 ==="
./dynajs tests/ml/test_ml_fn_spec.js
EOF

rc=0
legs="${*:-glibc musl amd64}"
nlegs=$(printf '%s\n' "$legs" | grep -c .)
LEG_JOBS=$(( (JOBS + nlegs - 1) / nlegs ))
[ "$LEG_JOBS" -ge 2 ] || LEG_JOBS=2

for leg in $legs; do
    case "$leg" in
        glibc) ensure_image dynajs:deps deps || rc=1 ;;
        musl)  ensure_image dynajs:deps-musl deps-musl || rc=1 ;;
        amd64) ensure_image dynajs:deps-amd64 deps linux/amd64 || rc=1 ;;
        gcc|uring) ensure_image dynajs:deps deps || rc=1 ;;
        *)     echo "unknown leg: $leg (want glibc, musl, amd64, gcc, uring)" >&2; rc=1 ;;
    esac
done

# One snapshot of the source for every leg, taken before any leg starts, so a caller that keeps working on the
# tree (the gate runs other stages beside this one) can never change what a leg builds. LINUX_ARCHIVE_READY, when
# set, is created once the snapshot is complete: that is the moment the caller may touch the tree again.
SHARED_ARCHIVE="$TMP/src.tar"
if [ "${DOCKER_SRC:-worktree}" = head ]; then
    git -C "$ROOT" archive --format=tar HEAD > "$SHARED_ARCHIVE" || exit 1
    echo "source archive: $(du -h "$SHARED_ARCHIVE" | cut -f1) of the committed tree"
else
    ( cd "$ROOT" && { git ls-files -co --exclude-standard
          [ -f tests/test-data.tsv ] && awk -F'\t' 'NR>1 && $1!="" {print $1}' tests/test-data.tsv; } | while IFS= read -r f; do
          if [ -e "$f" ]; then printf '%s\n' "$f"; fi; done > "$TMP/src.list" \
      && COPYFILE_DISABLE=1 tar --no-xattrs -cf "$SHARED_ARCHIVE" -T "$TMP/src.list" ) || exit 1
    echo "source archive: $(du -h "$SHARED_ARCHIVE" | cut -f1) of the working tree"
fi
[ -n "${LINUX_ARCHIVE_READY:-}" ] && : > "$LINUX_ARCHIVE_READY"

# gcc and uring legs build with -fharden-control-flow-redundancy: compute-bound suites run 10-20x slower
pids=""
for leg in $legs; do
    case "$leg" in
        glibc) ( trap - EXIT; run_leg glibc dynajs:deps dynajs-obj-arm64 "$TMP/glibc.sh" ) \
                   >"$TMP/glibc.log" 2>&1 & pids="$pids glibc:$!" ;;
        gcc)   ( trap - EXIT; run_leg gcc dynajs:deps dynajs-obj-gcc "$TMP/gcc.sh" -e DEV_SUITE_TIME_SCALE=4 ) \
                   >"$TMP/gcc.log" 2>&1 & pids="$pids gcc:$!" ;;
        uring) ( trap - EXIT; run_leg uring dynajs:deps dynajs-obj-uring "$TMP/uring.sh" -e DEV_SUITE_TIME_SCALE=4 ) \
                   >"$TMP/uring.log" 2>&1 & pids="$pids uring:$!" ;;
        musl)  ( trap - EXIT; run_leg musl dynajs:deps-musl dynajs-obj-musl "$TMP/musl.sh" ) \
                   >"$TMP/musl.log" 2>&1 & pids="$pids musl:$!" ;;
        amd64) ( trap - EXIT; run_leg amd64 dynajs:deps-amd64 dynajs-obj-amd64 "$TMP/amd64.sh" \
                   --platform linux/amd64 -e "QEMU_CPU=$(amd64_cpu_model)" -e DEV_SUITE_TIME_SCALE=12 \
                   -e 'LDFLAGS=-g -fuse-ld=lld --rtlib=compiler-rt' \
                   -e DYNAJS_REQUIRE_TOOLS=1 ) \
                   >"$TMP/amd64.log" 2>&1 & pids="$pids amd64:$!" ;;
    esac
done
for p in $pids; do
    leg="${p%%:*}"; pid="${p##*:}"
    wait "$pid" || rc=1
    grep -q ">> ${leg}: PASS" "$TMP/$leg.log" 2>/dev/null || rc=1
    mkdir -p "$ROOT/.dev/linux-logs" 2>/dev/null \
        && cp "$TMP/$leg.log" "$ROOT/.dev/linux-logs/$leg.log" 2>/dev/null \
        && echo "----- $leg: full log kept at .dev/linux-logs/$leg.log -----"
    echo "----- $leg log tail -----"
    if grep -q ">> ${leg}: PASS" "$TMP/$leg.log" 2>/dev/null; then
        tail -4 "$TMP/$leg.log" 2>/dev/null
    else
        grep -nE "^FAIL|  FAIL|error: |internal compiler" "$TMP/$leg.log" 2>/dev/null | head -30
        tail -15 "$TMP/$leg.log" 2>/dev/null
    fi
done

echo "=============================================================="
if [ "$rc" -eq 0 ]; then
    echo "RESULT: all legs PASS"
else
    echo "RESULT: at least one leg FAILED"
fi
echo "=============================================================="
exit "$rc"
