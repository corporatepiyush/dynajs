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
    PKGS="gcc libzstd-dev libbrotli-dev liburing-dev lz4 pkg-config make curl perl zip unzip git ca-certificates dash file"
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

  # Install user-space Homebrew in a short (<=26-char) prefix so all prebuilt Linux
  # bottles (latest LLVM/Clang, LLD, GCC, Binutils) pour without compiling from source.
  BREW_ROOT="$HOME/.brew"
  if [ -x /home/linuxbrew/.linuxbrew/bin/brew ]; then
    BREW_ROOT="/home/linuxbrew/.linuxbrew"
  elif [ ! -x "$BREW_ROOT/bin/brew" ]; then
    mkdir -p "$BREW_ROOT/Homebrew" "$BREW_ROOT/bin"
    if [ ! -d "$BREW_ROOT/Homebrew/.git" ]; then
      git clone --depth=1 https://github.com/Homebrew/brew "$BREW_ROOT/Homebrew"
    fi
    ln -sfn "$BREW_ROOT/Homebrew/bin/brew" "$BREW_ROOT/bin/brew"
  fi

  export HOMEBREW_NO_AUTO_UPDATE=1
  export HOMEBREW_NO_INSTALL_CLEANUP=1
  export HOMEBREW_NO_ANALYTICS=1
  eval "$("$BREW_ROOT/bin/brew" shellenv)"

  BREW_MISSING=""
  for f in llvm lld gcc; do
    if ! brew list --formula "$f" >/dev/null 2>&1; then
      BREW_MISSING="$BREW_MISSING $f"
    fi
  done
  if [ -n "$BREW_MISSING" ]; then
    # shellcheck disable=SC2086
    brew install $BREW_MISSING
  fi

  LLVM_BIN="$(brew --prefix llvm)/bin"
  LLD_BIN="$(brew --prefix lld)/bin"
  GCC_BIN="$(brew --prefix gcc)/bin"
  BINUTILS_BIN="$(brew --prefix binutils)/bin"
  GCC_REAL=$(ls "$GCC_BIN"/gcc-[0-9]* 2>/dev/null | sort -t- -k2 -n | tail -1 || true)
  GXX_REAL=$(ls "$GCC_BIN"/g++-[0-9]* 2>/dev/null | sort -t- -k2 -n | tail -1 || true)

  mkdir -p "$HOME/.local/bin"
  rm -f "$HOME/.local/bin/brew"
  if [ -x "$LLVM_BIN/clang" ]; then ln -sfn "$LLVM_BIN/clang" "$HOME/.local/bin/clang"; fi
  if [ -x "$LLVM_BIN/clang++" ]; then ln -sfn "$LLVM_BIN/clang++" "$HOME/.local/bin/clang++"; fi
  if [ -x "$LLVM_BIN/llvm-symbolizer" ]; then ln -sfn "$LLVM_BIN/llvm-symbolizer" "$HOME/.local/bin/llvm-symbolizer"; fi
  if [ -x "$LLD_BIN/lld" ]; then ln -sfn "$LLD_BIN/lld" "$HOME/.local/bin/lld"; fi
  if [ -x "$LLD_BIN/ld.lld" ]; then ln -sfn "$LLD_BIN/ld.lld" "$HOME/.local/bin/ld.lld"; fi
  if [ -n "$GCC_REAL" ] && [ -x "$GCC_REAL" ]; then ln -sfn "$GCC_REAL" "$HOME/.local/bin/gcc"; fi
  if [ -n "$GXX_REAL" ] && [ -x "$GXX_REAL" ]; then ln -sfn "$GXX_REAL" "$HOME/.local/bin/g++"; fi
  for tool in as ar ranlib nm objdump readelf strip; do
    if [ -x "$BINUTILS_BIN/$tool" ]; then
      ln -sfn "$BINUTILS_BIN/$tool" "$HOME/.local/bin/$tool"
    fi
  done

  BREW_LINE="[ -x \"$BREW_ROOT/bin/brew\" ] && eval \"\$(\"$BREW_ROOT/bin/brew\" shellenv)\""
  PATH_LINE='export PATH="$HOME/.local/bin:$PATH"'
  grep -qxF "$BREW_LINE" "$HOME/.bashrc" || echo "$BREW_LINE" >> "$HOME/.bashrc"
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
