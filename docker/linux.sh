#!/bin/sh
# linux.sh [--amd64] <command...> -- run a command against this tree inside a
# Linux container, fast.
#
# WHY THIS EXISTS. The obvious `docker run -v $PWD:/src ... cp -r /src/. /work`
# recipe costs, EVERY TIME:
#   * 529 MB copied, of which test262 alone is 265 MB and no build needs it
#   * an apt-get install of ~8 packages
#   * a full engine rebuild from zero on the VM's 4 CPUs
# Measured: that is minutes per run, and the deps and the copy are pure waste.
#
# So: the deps live in a CACHED image (docker/Dockerfile, target `deps`), and the
# copy is an INCLUDE list (owner directive) — only what the build consumes,
# the sources, tests and tools a build or a suite reads, plus docker/ — so test262, .obj,
# .git and host artifacts never enter the container at all. Build the image once with:
#
#     docker build --platform linux/arm64 --target deps -f docker/Dockerfile -t dynajs:deps .
#
# Examples:
#     docker/linux.sh sh -c 'CC=clang WERROR=0 ./build.sh release'
#     docker/linux.sh --amd64 sh -c 'CC=clang WERROR=0 ./build.sh release && ./dynajs tests/http/test_http_fn_spec.js'
#     docker/linux.sh sh -c 'CC=clang WERROR=0 IO_URING=1 ./build.sh release'
#
# seccomp=unconfined is NOT optional for io_uring: docker's stock profile denies
# io_uring_setup, so a probe reports "unsupported" on a kernel that supports it.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PLATFORM=linux/arm64
[ "${1:-}" = "--amd64" ] && { PLATFORM=linux/amd64; shift; }
[ $# -eq 0 ] && { echo "usage: $0 [--amd64] <command...>" >&2; exit 2; }

IMG="dynajs:deps-${PLATFORM#linux/}"
WANT=$(cat "$ROOT/docker/Dockerfile" "$ROOT/docker/build-sqlite.sh" | cksum | tr -d ' ')
HAVE=$(docker image inspect -f '{{index .Config.Labels "dynajs.recipe"}}' "$IMG" 2>/dev/null || true)
[ "$HAVE" = "$WANT" ] || {
    echo "building $IMG (recipe ${HAVE:-absent} -> $WANT)..." >&2
    IID=$(mktemp)
    docker build --load --platform "$PLATFORM" --target deps --label "dynajs.recipe=$WANT" -f "$ROOT/docker/Dockerfile" \
        --iidfile "$IID" -t "$IMG" "$ROOT" >/dev/null || exit 1
    if docker image inspect "localhost/$IMG" >/dev/null 2>&1; then docker tag "$(cat "$IID")" "localhost/$IMG" || exit 1; fi
    rm -f "$IID"
}

VOL="dynajs-obj-${PLATFORM#linux/}"
docker volume inspect "$VOL" >/dev/null 2>&1 || docker volume create "$VOL" >/dev/null

JOBS=${JOBS:-$(docker info --format '{{.NCPU}}' 2>/dev/null || echo 4)}

exec docker run --rm --init --pull=never \
    --platform "$PLATFORM" --security-opt seccomp=unconfined \
    --cpus "$JOBS" --memory 12g --tmpfs /tmp:exec,size=2g \
    -e "JOBS=$JOBS" -e J="$JOBS" \
    -v "$ROOT:/src:ro" -v "$VOL:/work/.obj" -w /work "$IMG" sh -c '
        copied=
        for e in build.sh VERSION repl.js dynajs.d.ts \
                 install.sh README.md src tests third_party tools \
                 examples bench docker pgo-data hello.c test_fib.c; do
            [ -e "/src/$e" ] && copied="$copied $e"
        done
        [ -n "$copied" ] || { echo "linux.sh: nothing to copy from /src" >&2; exit 2; }
        tar -C /src -cf - $copied 2>/dev/null | tar -C /work -xf -
        exec "$@"' sh "$@"
