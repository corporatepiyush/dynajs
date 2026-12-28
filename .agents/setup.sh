#!/usr/bin/env bash
# Idempotent, non-interactive development environment setup for DynaJS.
# Invoked automatically by .agents/environment.json in remote cloud environments.
set -euo pipefail

cd "$(dirname "$0")/.."

OS=$(uname -s)
JOBS=$( (command -v nproc >/dev/null 2>&1 && nproc) || sysctl -n hw.ncpu 2>/dev/null || echo 4 )

if [ "$OS" = Linux ]; then
  # Ensure non-interactive bash sessions (sourced via BASH_ENV) load PATH and PKG_CONFIG_PATH exports.
  [ -f "$HOME/.bashrc" ] || touch "$HOME/.bashrc"
  sed -i '/case \$- in/,/esac/d' "$HOME/.bashrc" 2>/dev/null || true

  if command -v apt-get >/dev/null 2>&1; then
    PKGS="clang-20 libclang-rt-20-dev lld-20 llvm-20 gcc-14 g++-14 libzstd-dev libbrotli-dev liburing-dev lz4 pkg-config make curl perl zip unzip"
    MISSING=""
    for p in $PKGS; do
      if ! dpkg -s "$p" >/dev/null 2>&1; then
        MISSING="$MISSING $p"
      fi
    done
    if [ -n "$MISSING" ]; then
      SUDO=""
      if [ "$(id -u)" -ne 0 ]; then
        SUDO="sudo"
      fi
      $SUDO env DEBIAN_FRONTEND=noninteractive apt-get update
      # shellcheck disable=SC2086
      $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends $MISSING
    fi
  fi

  mkdir -p "$HOME/.local/bin"
  if [ -x /usr/bin/clang-20 ]; then ln -sfn /usr/bin/clang-20 "$HOME/.local/bin/clang"; fi
  if [ -x /usr/bin/clang++-20 ]; then ln -sfn /usr/bin/clang++-20 "$HOME/.local/bin/clang++"; fi
  if [ -x /usr/bin/lld-20 ]; then ln -sfn /usr/bin/lld-20 "$HOME/.local/bin/lld"; fi
  if [ -x /usr/bin/llvm-symbolizer-20 ]; then ln -sfn /usr/bin/llvm-symbolizer-20 "$HOME/.local/bin/llvm-symbolizer"; fi
  if [ -x /usr/bin/gcc-14 ]; then ln -sfn /usr/bin/gcc-14 "$HOME/.local/bin/gcc"; fi
  if [ -x /usr/bin/g++-14 ]; then ln -sfn /usr/bin/g++-14 "$HOME/.local/bin/g++"; fi

  PATH_LINE='export PATH="$HOME/.local/bin:$PATH"'
  grep -qxF "$PATH_LINE" "$HOME/.bashrc" || echo "$PATH_LINE" >> "$HOME/.bashrc"
  export PATH="$HOME/.local/bin:$PATH"
fi

DEPS_PREFIX="$HOME/.local/dynajs-deps"
mkdir -p "$DEPS_PREFIX"
export PKG_CONFIG_PATH="$DEPS_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"

if command -v brew >/dev/null 2>&1; then
  for p in openssl@3.5 sqlite zstd brotli; do
    bp=$(brew --prefix --installed "$p" 2>/dev/null || true)
    if [ -n "$bp" ] && [ -d "$bp/lib/pkgconfig" ]; then
      PKG_CONFIG_PATH="$PKG_CONFIG_PATH:$bp/lib/pkgconfig"
    fi
  done
fi

SQLITE_MIN=$(awk -F= '/^DEP_SQLITE_MIN=/{print $2; exit}' build.sh)
OPENSSL_SERIES=$(awk -F= '/^DEP_OPENSSL_SERIES=/{print $2; exit}' build.sh)
OPENSSL_VERSION=$(awk -F= '/^OPENSSL_VERSION=/{print $2; exit}' install.sh)
OPENSSL_SHA256=$(awk -F= '/^OPENSSL_SHA256=/{print $2; exit}' install.sh)

CC_BUILD=$(sh tools/cc-default.sh)
TMP_SQ=""
TMP_OSSL=""
trap 'rm -rf "${TMP_SQ:-}" "${TMP_OSSL:-}"' EXIT

if ! pkg-config --atleast-version="$SQLITE_MIN" sqlite3 2>/dev/null; then
  TMP_SQ=$(mktemp -d)
  CC="$CC_BUILD" JOBS="$JOBS" WORK="$TMP_SQ" sh docker/build-sqlite.sh "$DEPS_PREFIX"
  rm -rf "$TMP_SQ"
  TMP_SQ=""
fi

OSSL_VER=$(pkg-config --modversion openssl 2>/dev/null || true)
case "$OSSL_VER" in
  "$OPENSSL_SERIES".*) ;;
  *)
    TMP_OSSL=$(mktemp -d)
    TGZ="openssl-$OPENSSL_VERSION.tar.gz"
    URL="https://github.com/openssl/openssl/releases/download/openssl-$OPENSSL_VERSION/$TGZ"
    curl -fsSL -o "$TMP_OSSL/$TGZ" "$URL"
    GOT=$( (sha256sum "$TMP_OSSL/$TGZ" 2>/dev/null || shasum -a 256 "$TMP_OSSL/$TGZ") | awk '{print $1}' )
    if [ "$GOT" != "$OPENSSL_SHA256" ]; then
      echo "setup: OpenSSL sha256 mismatch: $GOT != $OPENSSL_SHA256" >&2
      exit 1
    fi
    tar -xzf "$TMP_OSSL/$TGZ" -C "$TMP_OSSL"
    (
      cd "$TMP_OSSL/openssl-$OPENSSL_VERSION"
      OSSL_DIR=/etc/ssl
      if [ ! -d "$OSSL_DIR" ]; then
        OSSL_DIR="$DEPS_PREFIX/ssl"
      fi
      CC="$CC_BUILD" ./Configure --prefix="$DEPS_PREFIX" --openssldir="$OSSL_DIR" --libdir=lib no-shared no-tests
      make -j"$JOBS"
      make install_sw
    )
    rm -rf "$TMP_OSSL"
    TMP_OSSL=""
    ;;
esac

if [ "$OS" = Linux ]; then
  PC_LINE='export PKG_CONFIG_PATH="$HOME/.local/dynajs-deps/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"'
  grep -qxF "$PC_LINE" "$HOME/.bashrc" || echo "$PC_LINE" >> "$HOME/.bashrc"
fi

WERROR=0 ./build.sh release
