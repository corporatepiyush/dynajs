#!/usr/bin/env bash
# docker/interop-test.sh: start real-peer services via compose, run tests/interop/test_interop_*.js, tear down on EXIT.
# Usage: docker/interop-test.sh [SUITE...]
set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$PWD
COMPOSE_FILE="$ROOT/docker/compose.interop.yml"
DYNA_BIN="${DYNA_BIN:-$ROOT/dynajs}"

if [ ! -x "$DYNA_BIN" ]; then
    echo "interop-test: binary not executable: $DYNA_BIN" >&2
    exit 2
fi

if [ -n "${COMPOSE_CMD:-}" ]; then
    # shellcheck disable=SC2206
    COMPOSE=($COMPOSE_CMD)
elif command -v docker >/dev/null 2>&1 && docker compose version >/dev/null 2>&1; then
    COMPOSE=(docker compose)
elif command -v podman >/dev/null 2>&1 && podman compose version >/dev/null 2>&1; then
    COMPOSE=(podman compose)
else
    echo "interop-test: neither 'docker compose' nor 'podman compose' is available" >&2
    exit 2
fi

if ! command -v ssh-keygen >/dev/null 2>&1; then
    echo "interop-test: ssh-keygen is required to generate ephemeral Ed25519 keys" >&2
    exit 2
fi

PROJECT="dyna-interop-$$"
WORK="$ROOT/.agent-work/interop-$$"
mkdir -p "$WORK"

cleanup() {
    "${COMPOSE[@]}" -p "$PROJECT" -f "$COMPOSE_FILE" down -v --remove-orphans >/dev/null 2>&1 || true
    rm -rf "$WORK"
}
trap cleanup EXIT INT TERM

# Ephemeral Ed25519 keypair for OpenSSH peer auth
SSH_KEY="$WORK/id_ed25519"
ssh-keygen -t ed25519 -f "$SSH_KEY" -N "" -q || { echo "interop-test: ssh-keygen failed" >&2; exit 2; }
chmod 600 "$SSH_KEY"

export DYNA_INTEROP_PG_PORT="${DYNA_INTEROP_PG_PORT:-15432}"
export DYNA_INTEROP_MYSQL_PORT="${DYNA_INTEROP_MYSQL_PORT:-13306}"
export DYNA_INTEROP_REDIS_PORT="${DYNA_INTEROP_REDIS_PORT:-16379}"
export DYNA_INTEROP_NATS_PORT="${DYNA_INTEROP_NATS_PORT:-14222}"
export DYNA_INTEROP_MQTT_PORT="${DYNA_INTEROP_MQTT_PORT:-11883}"
export DYNA_INTEROP_MINIO_PORT="${DYNA_INTEROP_MINIO_PORT:-19000}"
export DYNA_INTEROP_SSH_PORT="${DYNA_INTEROP_SSH_PORT:-12222}"
export DYNA_INTEROP_HTTP_PORT="${DYNA_INTEROP_HTTP_PORT:-18080}"
export DYNA_INTEROP_SMTP_PORT="${DYNA_INTEROP_SMTP_PORT:-13025}"
export DYNA_INTEROP_IMAP_PORT="${DYNA_INTEROP_IMAP_PORT:-13143}"
export DYNA_INTEROP_POP3_PORT="${DYNA_INTEROP_POP3_PORT:-13110}"
export DYNA_INTEROP_OTEL_PORT="${DYNA_INTEROP_OTEL_PORT:-14318}"
export DYNA_INTEROP_SSH_PUBKEY="$SSH_KEY.pub"

t0=$(date +%s)
echo "interop-test: starting services with ${COMPOSE[*]} (project $PROJECT)..."
if ! "${COMPOSE[@]}" -p "$PROJECT" -f "$COMPOSE_FILE" up -d --wait; then
    echo "interop-test: compose up failed; container logs:" >&2
    "${COMPOSE[@]}" -p "$PROJECT" -f "$COMPOSE_FILE" logs --tail=30 >&2 || true
    exit 1
fi

export DYNA_INTEROP_RUN=1
export DYNA_INTEROP_PG_HOST="127.0.0.1"
export DYNA_INTEROP_PG_USER="dyna"
export DYNA_INTEROP_PG_PASS="dyna"
export DYNA_INTEROP_PG_DB="dyna"
export DYNA_INTEROP_MYSQL_HOST="127.0.0.1"
export DYNA_INTEROP_MYSQL_USER="dyna"
export DYNA_INTEROP_MYSQL_PASS="dyna"
export DYNA_INTEROP_MYSQL_DB="dyna"
export DYNA_INTEROP_NATS_HOST="127.0.0.1"
export DYNA_INTEROP_MQTT_HOST="127.0.0.1"
export DYNA_INTEROP_REDIS_HOST="127.0.0.1"
export DYNA_INTEROP_S3_ENDPOINT="http://127.0.0.1:$DYNA_INTEROP_MINIO_PORT"
export DYNA_INTEROP_S3_KEY="dynakey"
export DYNA_INTEROP_S3_SECRET="dynasecret123"
export DYNA_INTEROP_S3_BUCKET="dyna-interop"
export DYNA_INTEROP_SSH_HOST="127.0.0.1"
export DYNA_INTEROP_SSH_USER="dyna"
export DYNA_INTEROP_SSH_KEY="$SSH_KEY"
export DYNA_INTEROP_HTTP_URL="http://127.0.0.1:$DYNA_INTEROP_HTTP_PORT"
export DYNA_INTEROP_WS_URL="ws://127.0.0.1:$DYNA_INTEROP_HTTP_PORT/ws"
export DYNA_INTEROP_MAIL_HOST="127.0.0.1"
export DYNA_INTEROP_OTEL_URL="http://127.0.0.1:$DYNA_INTEROP_OTEL_PORT"

if [ $# -gt 0 ]; then
    SUITES=("$@")
else
    SUITES=()
    for f in tests/interop/test_interop_*.js; do
        [ -f "$f" ] && SUITES+=("$f")
    done
fi

if [ ${#SUITES[@]} -eq 0 ]; then
    echo "interop-test: no suites found under tests/interop/" >&2
    exit 2
fi

passed=0
failed=0
for s in "${SUITES[@]}"; do
    echo "=== running $s ==="
    if "$DYNA_BIN" "$s"; then
        passed=$((passed + 1))
    else
        rc=$?
        echo "FAIL: $s (rc=$rc)" >&2
        failed=$((failed + 1))
    fi
done

elapsed=$(( $(date +%s) - t0 ))
echo "interop-test: $passed/${#SUITES[@]} suites passed, $failed failed in ${elapsed}s"
[ "$failed" -eq 0 ]
