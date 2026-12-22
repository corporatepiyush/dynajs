#!/usr/bin/env bash
# docker/linux-quick.sh: routine Linux x86_64 check (wrapping docker/build-and-test.sh) and --uring verification.
# Usage: docker/linux-quick.sh [--amd64|--uring|--all] [--full] [--scope "tests/..."] [--ctest "NAMES"]
set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$PWD

MODE="amd64"
FULL=0
SCOPE="${DOCKER_SCOPE:-tests/core tests/net tests/http tests/crypto tests/bytes}"
CTEST="${DOCKER_CTEST:-test-crc32c-hw test-sha256-hw test-simd-x86}"

usage() {
    cat <<'EOF'
Usage: docker/linux-quick.sh [OPTIONS]
  --amd64          run scoped Linux x86_64 build+test via docker/build-and-test.sh (default)
  --uring          build epoll + IO_URING=1 in Linux container, verify dyna-aio-uring.c, run docker/uring-tests.sh
  --all            run both --amd64 and --uring
  --full           run unscoped full amd64 leg (overrides default smoke DOCKER_SCOPE)
  --scope "DIRS"   override DOCKER_SCOPE for --amd64
  --ctest "NAMES"  override DOCKER_CTEST for --amd64
  -h, --help       show this help
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --amd64|--x86_64) MODE="amd64" ;;
        --uring)          MODE="uring" ;;
        --all)            MODE="all" ;;
        --full)           FULL=1 ;;
        --scope)          shift; SCOPE="${1:-}" ;;
        --ctest)          shift; CTEST="${1:-}" ;;
        -h|--help)        usage; exit 0 ;;
        *)                echo "linux-quick: unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

t0=$(date +%s)

run_amd64() {
    echo "=============================================================="
    if [ "$FULL" -eq 1 ]; then
        echo ">> linux-quick: full Linux x86_64 leg (docker/build-and-test.sh amd64)"
        echo "=============================================================="
        DOCKER_SCOPE="" DOCKER_CTEST="" bash "$ROOT/docker/build-and-test.sh" amd64
    else
        echo ">> linux-quick: scoped Linux x86_64 check (scope: $SCOPE)"
        echo "=============================================================="
        DOCKER_SCOPE="$SCOPE" DOCKER_CTEST="$CTEST" bash "$ROOT/docker/build-and-test.sh" amd64
    fi
}

recipe_hash() {
    cat "$ROOT/docker/Dockerfile" "$ROOT/docker/build-sqlite.sh" | cksum | tr -d ' '
}

ensure_deps_image() {
    local tag="dynajs:deps" want have iid
    want=$(recipe_hash)
    have=$(docker image inspect -f '{{index .Config.Labels "dynajs.recipe"}}' "$tag" 2>/dev/null || true)
    [ "$have" = "$want" ] && return 0
    echo "linux-quick: building cached toolchain image $tag (recipe ${have:-absent} -> $want)..."
    iid=$(mktemp)
    docker build --load --target deps --label "dynajs.recipe=$want" \
        -f "$ROOT/docker/Dockerfile" --iidfile "$iid" -t "$tag" "$ROOT" >/dev/null || { rm -f "$iid"; return 1; }
    if docker image inspect "localhost/$tag" >/dev/null 2>&1; then
        docker tag "$(cat "$iid")" "localhost/$tag" || { rm -f "$iid"; return 1; }
    fi
    rm -f "$iid"
}

run_uring() {
    echo "=============================================================="
    echo ">> linux-quick: Linux io_uring build + docker/uring-tests.sh"
    echo "=============================================================="
    ensure_deps_image || return 1

    local jobs scratch work archive
    jobs="${JOBS:-$(docker info --format '{{.NCPU}}' 2>/dev/null || echo 4)}"
    scratch="$ROOT/.agent-work"
    mkdir -p "$scratch"
    work=$(mktemp -d "$scratch/linux-uring.XXXXXX")
    archive="$work/src.tar"

    (
        cd "$ROOT" && {
            git ls-files -co --exclude-standard
            [ -f tests/test-data.tsv ] && awk -F'\t' 'NR>1 && $1!="" {print $1}' tests/test-data.tsv
        } | while IFS= read -r f; do
            if [ -e "$f" ]; then printf '%s\n' "$f"; fi
        done > "$work/src.list" && COPYFILE_DISABLE=1 tar --no-xattrs -cf "$archive" -T "$work/src.list"
    ) || { rm -rf "$work"; return 1; }

    docker volume inspect dynajs-obj-uring-quick >/dev/null 2>&1 \
        || docker volume create dynajs-obj-uring-quick >/dev/null

    local rc=0
    docker run --rm --init --pull=never \
        --security-opt seccomp=unconfined --security-opt label=disable \
        --cpus "$jobs" --memory 12g --tmpfs /tmp:exec,size=2g --ulimit memlock=-1:-1 \
        -e "JOBS=$jobs" -e DYNA_COMPAT_ONLY=1 \
        -v "dynajs-obj-uring-quick:/src/.obj" \
        -v "$archive:/tmp/src.tar:ro" \
        -w /src dynajs:deps sh -c '
            set -eu
            tar -C /src -xf /tmp/src.tar
            echo ">> building epoll binary (CC=gcc)..."
            env J="$JOBS" CC=gcc ./build.sh release
            cp ./dynajs /usr/local/bin/dyna-epoll
            echo ">> building io_uring binary (CC=gcc IO_URING=1)..."
            env J="$JOBS" CC=gcc IO_URING=1 ./build.sh release
            test -f .obj/release/src/dyna-aio-uring.o || { echo "FAIL: dyna-aio-uring.o missing"; exit 1; }
            echo ">> verified: src/dyna-aio-uring.c compiled cleanly"
            cp ./dynajs /usr/local/bin/dyna-uring
            exec sh /src/docker/uring-tests.sh
        ' || rc=$?

    rm -rf "$work"
    return "$rc"
}

rc=0
case "$MODE" in
    amd64) run_amd64 || rc=$? ;;
    uring) run_uring || rc=$? ;;
    all)
        run_amd64 || rc=$?
        run_uring || rc=$?
        ;;
esac

elapsed=$(( $(date +%s) - t0 ))
echo "linux-quick ($MODE): $([ "$rc" -eq 0 ] && echo PASS || echo FAIL) in ${elapsed}s"
exit "$rc"
