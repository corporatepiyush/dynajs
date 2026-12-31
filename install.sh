#!/usr/bin/env bash
# Usage: ./install.sh [--prefix DIR] [--jobs N] [--core] [--with-data] [--with-net-extra] [--with-media] [--with-deps] [--with-sdl] [--with-raylib] [--with-ui] [--with-uring] [-v|-q] [--dry-run] [--uninstall] [-h]
# Env: DYNAJS_PREFIX, DYNAJS_JOBS, DYNAJS_VERBOSE, HOMEBREW_PREFIX, DYNAJS_BREW_INSTALLER, NO_COLOR; a flag wins over its variable. --help prints the full text.
#
# install.sh — install, reinstall, or upgrade the DynaJS runtime.
#
# There is exactly ONE install mechanism: the latest commit on master of the
# upstream repository. No version selection, no alternate sources — re-running
# the script is how you get current. This script always performs a CLEAN
# install: it (re)clones the source into a build cache, builds from scratch
# with the full native standard library (TLS / HTTPS / JWT included when
# OpenSSL >= 3 is visible to pkg-config), and OVERWRITES any previous `dynajs`
# binary at the install prefix. Running it again is how you upgrade (it pulls
# the latest source and rebuilds) or repair a broken install (it discards the
# old build tree entirely).
#
# It asks no questions and reads nothing from stdin, so it is safe to pipe from
# curl (pass options after `bash -s --`). Everything it is about to do is
# printed before it does it.
#
# Modes/flags (--help prints the full text):
#   --prefix DIR     binary goes to DIR/bin; default /usr/local, falling back
#                    to $HOME/.local when /usr/local/bin is unwritable and
#                    sudo is unavailable
#   --jobs N         parallel build jobs (default: CPU count)
#   --with-deps      install missing prerequisites via the system package
#                    manager (brew/apt/dnf/yum/pacman/pkg; installs Homebrew
#                    itself when no manager is found)
#   --with-uring     Linux: build the io_uring backend (needs liburing)
#   --verbose / -v   stream the build live      --quiet / -q   warnings only
#   --dry-run        print the preflight report + plan, then stop
#   --uninstall      remove the installed binary and exit (cache is kept)
#
# Environment: DYNAJS_PREFIX / DYNAJS_JOBS / DYNAJS_VERBOSE (same settings as
# the flags; a flag wins), DYNAJS_BREW_INSTALLER (where --with-deps fetches
# Homebrew from), HOMEBREW_PREFIX (read, never written), NO_COLOR (any value
# disables colour), XDG_CACHE_HOME (build-cache root, default ~/.cache).
#
# Flow: preflight — pkg-config probes for sqlite/zstd/brotli/OpenSSL run in
# PARALLEL (cached under <cache>/dynajs-build/probes, invalidated after any
# package install) — then the git clone runs IN THE BACKGROUND while the
# dependency checks proceed, then build (CONFIG_NATIVE_MODULES=y,
# CONFIG_HARDEN=y -- per-flag probed, so a foreign toolchain that rejects one
# hardening flag still gets a working build; NEVER -Werror, a new warning on
# an unknown toolchain must not break an install; plus CONFIG_TLS=y when the
# OpenSSL probe passed, plus CONFIG_CLANG=y on Linux/clang), install (sudo
# only when the bindir needs it), a smoke verify (dyna:hash known-answer,
# uuid/encoding/json/file), and PATH advice.
#
# Exit codes / failure UX: rc=0 ok; rc=1 first error (the ERR trap names the
# line and prints the log tail); rc=130 interrupted — nothing was installed.
# The full log always lands at <cache>/dynajs-build/install.log.
#
# Gotchas:
# - Optional libraries degrade, never fail: a missing sqlite/zstd/brotli probe
#   just leaves those codecs out; only git/compiler are fatal.
# - macOS takes brotli from the system libcompression, not pkg-config.
# - Unwritable /usr/local/bin + no sudo silently retargets to $HOME/.local/bin
#   (the preflight report names the decision).
# - The background clone is killed on any error or interrupt (kill_clone), so a
#   failed install never leaves a half-fetched tree running.

set -Eeuo pipefail

REPO_URL="https://github.com/corporatepiyush/dynajs.git"
PREFIX_DEFAULT="/usr/local"
BINARY_NAME="dynajs"

PREFIX="${DYNAJS_PREFIX:-$PREFIX_DEFAULT}"
JOBS="${DYNAJS_JOBS:-}"
VERBOSE="${DYNAJS_VERBOSE:-0}"
QUIET=0
WITH_DEPS=0
WITH_SDL=0
WITH_RAYLIB=0
WITH_UI=0
WITH_URING=0
DYNA_TIER=full
WITH_DATA=0
WITH_NET_EXTRA=0
WITH_MEDIA=0
RAYLIB_PREFIX="${RAYLIB_PREFIX:-}"
DO_UNINSTALL=0
DRY_RUN=0

if [ -z "${HOME:-}" ]; then
    echo "install.sh: HOME is not set; it is needed for the build cache and the default prefix" >&2
    exit 1
fi
BUILD_ROOT="${XDG_CACHE_HOME:-$HOME/.cache}/dynajs-build"
SRC_DIR="$BUILD_ROOT/src"
LOG_FILE="$BUILD_ROOT/install.log"

START_TIME=$SECONDS
INSTALLED_PATH=""
INSTALLED_BINDIR=""
PREVIOUS_VERSION=""
ERR_REPORTED=0
CLONE_PID=""
PROBES_DIR="$BUILD_ROOT/probes"
PROBES_FRESH=0
P_SQLITE="" P_ZSTD="" P_TLS="" P_BROTLI="" P_SQLITE_SEEN="" P_TLS_SEEN=""

# Hard dependencies, at these releases (build.sh's DEP_* and docker/build-sqlite.sh carry
# the same numbers; tools/check-dep-pins.sh fails when they drift). Where the package
# manager's copy is older, the pinned source release is built STATIC into $DEPS_PREFIX,
# so the installed binary does not depend on the cache.
SQLITE_MIN=3.55.0
SQLITE_TARBALL="sqlite-autoconf-3550000.tar.gz"
SQLITE_URL="https://www.sqlite.org/2026/$SQLITE_TARBALL"
SQLITE_SHA256=1d9c4569215c99f8e8e1c4a8aa405a89105de45bb1ce010a6bfba9dfa74049e8
OPENSSL_SERIES=3.5
OPENSSL_VERSION=3.5.10
OPENSSL_URL="https://github.com/openssl/openssl/releases/download/openssl-$OPENSSL_VERSION/openssl-$OPENSSL_VERSION.tar.gz"
OPENSSL_SHA256=809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03
SDL3_MIN=3.4.22
SDL3_TAG=release-3.4.22
SDL3_COMMIT=4efb4a0d95e8187a77f2574d197e6843e483c5bf
RAYLIB_MIN=6.2
DEPS_PREFIX="$BUILD_ROOT/deps"
PKG_CONFIG_PATH="$DEPS_PREFIX/lib/pkgconfig:$DEPS_PREFIX/lib64/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export PKG_CONFIG_PATH

usage() {
    cat <<'EOF'
install.sh — install, reinstall, or upgrade the DynaJS runtime.

USAGE
  ./install.sh [options]
  curl -fsSL https://raw.githubusercontent.com/corporatepiyush/dynajs/master/install.sh | bash
  curl -fsSL .../install.sh | bash -s -- --prefix "$HOME/.local"

OPTIONS
  --prefix DIR    Install prefix; the binary goes to DIR/bin. Default /usr/local
                  (falls back to $HOME/.local when /usr/local/bin is not
                  writable and sudo is unavailable).
  --jobs N        Parallel build jobs. Default: the CPU count.
  --with-deps     Install missing build prerequisites with the system package
                  manager (brew/apt/dnf/pacman/pkg), and build the hard
                  dependencies from their pinned, sha256-checked releases where
                  the packaged ones are too old: SQLite >= 3.55.0 and OpenSSL
                  3.5.x (static, into the build cache). Off by default; without
                  it a missing or old SQLite/OpenSSL stops the install.
  --with-sdl      Build the optional dyna:sdl module (SDL >= 3.4.22): the package
                  manager's SDL3 when it is new enough, else SDL 3.4.22 built from
                  its release tag (commit pinned) into the build cache.
  --with-raylib   Build the optional dyna:raylib module (raylib >= 6.2): Homebrew's
                  raylib on macOS, else the distribution's when it is new enough,
                  else raylib 6.2 built from its GitHub tag (commit pinned) into
                  the build cache.
  --with-ui       Build the optional dyna:ui module (immediate-mode UI kit): fetches
                  its pinned, sha256-checked inputs (stb_truetype, stb_textedit,
                  ProggyClean, Inter) with tools/fetch-ui-deps.sh. Alone it draws in
                  memory; add --with-sdl or --with-raylib to draw into a window.
  --core          Build the slim core tier (engine + web standards + essential
                  modules only; add packs below as needed).
  --with-data     With --core: include data/search/ML pack (kv, fts, vec,
                  dataframe, ml, mmapds, lexparse, docdb, mathx, ts, nlp, nn,
                  transformer, simd, sql, jobqueue, decimal).
  --with-net-extra With --core: include extended network/security pack (ssh,
                  sftp, wireguard, mesh, postgres, redis, s3, webrtc, ftp, smtp,
                  imap, pop3, dkim, smpp, dns, proxy, scrape, oauth2, webauthn,
                  fido, otp, llm, asn1, protobuf).
  --with-media    With --core: include media pack (image, audio, canvas, svg, pdf).
  --with-uring    Linux only: build the io_uring I/O backend (IO_URING=1) and link
                  liburing. The package manager installs liburing when it is
                  missing; on other systems the flag is ignored with a warning.
  --verbose, -v   Stream the build output and print every command that runs.
  --quiet, -q     Only warnings and errors.
  --dry-run       Print the plan and the preflight report, then stop.
  --uninstall     Remove the installed dynajs binary and exit.
  --help, -h      This text.

ENVIRONMENT
  DYNAJS_PREFIX, DYNAJS_JOBS, DYNAJS_VERBOSE
                  The same settings, for when passing flags through a pipe is
                  awkward. A command-line flag wins over the variable.
  HOMEBREW_PREFIX A Homebrew installed somewhere other than the usual prefix.
                  Read, never written.
  DYNAJS_BREW_INSTALLER
                  Where --with-deps fetches Homebrew from. Default: the official
                  installer. Point it at a mirror you trust, or at a copy.
  NO_COLOR        Any value disables colour.

WHAT IT DOES
  Clones into ~/.cache/dynajs-build, builds with CONFIG_NATIVE_MODULES=y and
  CONFIG_HARDEN=y, and installs one static, dependency-free binary (with
  --with-sdl or --with-raylib it links those libraries and needs them at run
  time). The full
  build log is kept at ~/.cache/dynajs-build/install.log whether it succeeds
  or fails.

REQUIREMENTS
  git and a C compiler (clang preferred: it builds the fast tail-call interpreter; GCC accepted), on macOS, Linux
  or FreeBSD. On Windows, use WSL.
EOF
    exit 0
}

if [ -t 1 ] && [ -z "${NO_COLOR:-}" ]; then
    C_BOLD=$(printf '\033[1m'); C_RED=$(printf '\033[31m'); C_GRN=$(printf '\033[32m')
    C_YLW=$(printf '\033[33m'); C_BLU=$(printf '\033[34m'); C_DIM=$(printf '\033[2m')
    C_OFF=$(printf '\033[0m')
else
    C_BOLD=""; C_RED=""; C_GRN=""; C_YLW=""; C_BLU=""; C_DIM=""; C_OFF=""
fi

info()  { [ "$QUIET" -eq 1 ] || printf '\n%s==>%s %s%s%s\n' "$C_BLU$C_BOLD" "$C_OFF" "$C_BOLD" "$*" "$C_OFF"; }
step()  { [ "$QUIET" -eq 1 ] || printf '  %s-%s %s\n' "$C_GRN" "$C_OFF" "$*"; }
item()  { [ "$QUIET" -eq 1 ] || printf '  %s-%s %-11s %s\n' "$C_GRN" "$C_OFF" "$1" "$2"; }
note()  { [ "$QUIET" -eq 1 ] || printf '    %s%s%s\n' "$C_DIM" "$*" "$C_OFF"; }
debug() { [ "$VERBOSE" -eq 1 ] && printf '  %s[debug] %s%s\n' "$C_DIM" "$*" "$C_OFF" >&2; return 0; }
warn()  { printf '%swarning:%s %s\n' "$C_YLW" "$C_OFF" "$*" >&2; }
kill_clone() {
    [ -z "${CLONE_PID:-}" ] && return 0
    if command -v pkill >/dev/null 2>&1; then pkill -TERM -P "$CLONE_PID" 2>/dev/null || true; fi
    kill "$CLONE_PID" 2>/dev/null || true
    CLONE_PID=""
}
die()   { kill_clone; printf '\n%serror:%s %s\n' "$C_RED$C_BOLD" "$C_OFF" "$*" >&2; exit 1; }

binary_version() { "$1" --help 2>&1 | head -1 || true; }

run() { debug "\$ $*"; "$@"; }

elapsed() {
    local s=$(( SECONDS - ${1:-$START_TIME} ))
    if [ "$s" -ge 60 ]; then printf '%dm %02ds' $(( s / 60 )) $(( s % 60 ))
    else printf '%ds' "$s"; fi
}

dump_log() {
    if [ -s "$LOG_FILE" ]; then
        printf '\n%s---- last 25 lines of %s ----%s\n' "$C_DIM" "$LOG_FILE" "$C_OFF" >&2
        tail -25 "$LOG_FILE" >&2
        printf '%s---- end of log ----%s\n' "$C_DIM" "$C_OFF" >&2
    fi
    printf '\n%sFull log: %s%s\n' "$C_DIM" "$LOG_FILE" "$C_OFF" >&2
    printf '%sRe-run with --verbose for a live transcript, or report it at%s\n' \
        "$C_DIM" "$C_OFF" >&2
    printf '%s  https://github.com/corporatepiyush/dynajs/issues%s\n' "$C_DIM" "$C_OFF" >&2
}

die_log() { kill_clone; printf '\n%serror:%s %s\n' "$C_RED$C_BOLD" "$C_OFF" "$*" >&2; dump_log; exit 1; }

on_error() {
    local rc=$? line=${1:-?}
    kill_clone
    [ "$ERR_REPORTED" -eq 0 ] || exit "$rc"
    ERR_REPORTED=1
    printf '\n%serror:%s the installer stopped unexpectedly at line %s (exit %s).\n' \
        "$C_RED$C_BOLD" "$C_OFF" "$line" "$rc" >&2
    dump_log
    exit "$rc"
}
trap 'on_error $LINENO' ERR
trap 'kill_clone; printf "\n%sinterrupted.%s Nothing was installed.\n" "$C_YLW" "$C_OFF" >&2; exit 130' INT

need_int() {
    case "$2" in
        ''|*[!0-9]*) die "$1 needs a positive whole number, got '$2'" ;;
    esac
    [ "$2" -gt 0 ] || die "$1 needs a positive whole number, got '$2'"
}

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix)    PREFIX="${2:?--prefix needs a directory}"; shift 2 ;;
        --prefix=*)  PREFIX="${1#*=}"; shift ;;
        --jobs)      need_int --jobs "${2:-}"; JOBS="$2"; shift 2 ;;
        --jobs=*)    need_int --jobs "${1#*=}"; JOBS="${1#*=}"; shift ;;
        --with-deps) WITH_DEPS=1; shift ;;
        --with-sdl)  WITH_SDL=1; shift ;;
        --with-raylib) WITH_RAYLIB=1; shift ;;
        --with-ui)   WITH_UI=1; shift ;;
        --core) DYNA_TIER=core; shift ;;
        --with-data) WITH_DATA=1; shift ;;
        --with-net-extra) WITH_NET_EXTRA=1; shift ;;
        --with-media) WITH_MEDIA=1; shift ;;
        --with-uring) WITH_URING=1; shift ;;
        --uninstall) DO_UNINSTALL=1; shift ;;
        -v|--verbose) VERBOSE=1; shift ;;
        -q|--quiet)  QUIET=1; shift ;;
        --dry-run)   DRY_RUN=1; shift ;;
        -h|--help)   usage ;;
        *)           die "unknown option: $1  (try --help)" ;;
    esac
done
[ -n "$PREFIX" ] || die "--prefix cannot be empty"
[ "$VERBOSE" -eq 1 ] && QUIET=0

UNAME_S="$(uname -s)"
UNAME_M="$(uname -m)"
case "$UNAME_S" in
    Darwin)  OS="macos" ;;
    Linux)   OS="linux" ;;
    FreeBSD) OS="freebsd" ;;
    *)       die "unsupported OS: $UNAME_S  (supported: macOS, Linux, FreeBSD; on Windows use WSL)" ;;
esac

cpu_count() {
    if command -v nproc >/dev/null 2>&1; then nproc
    elif command -v sysctl >/dev/null 2>&1; then sysctl -n hw.ncpu
    else echo 4; fi
}
[ -n "$JOBS" ] || JOBS="$(cpu_count)"
need_int DYNAJS_JOBS "$JOBS"

os_pretty() {
    case "$OS" in
        macos) printf 'macOS %s' "$(sw_vers -productVersion 2>/dev/null || uname -r)" ;;
        linux) if [ -r /etc/os-release ]; then
                   # shellcheck disable=SC1091  # /etc/os-release is the distro's own file
                   ( . /etc/os-release; printf '%s' "${PRETTY_NAME:-Linux}" )
               else printf 'Linux %s' "$(uname -r)"; fi ;;
        *)     printf '%s %s' "$UNAME_S" "$(uname -r)" ;;
    esac
}

resolve_bindir() {
    if [ "$PREFIX" != "$PREFIX_DEFAULT" ]; then
        echo "$PREFIX/bin"; return
    fi
    if [ -w "$PREFIX/bin" ] || [ -w "$PREFIX" ] || command -v sudo >/dev/null 2>&1; then
        echo "$PREFIX/bin"
    else
        echo "$HOME/.local/bin"
    fi
}

is_dynajs_file() {
    [ -f "$1" ] && LC_ALL=C grep -a -q 'DynaJS' "$1" 2>/dev/null
}

if [ "$DO_UNINSTALL" -eq 1 ]; then
    info "Uninstalling DynaJS"
    removed=0
    for dir in "$PREFIX/bin" "$HOME/.local/bin" "/usr/local/bin"; do
        target="$dir/$BINARY_NAME"
        debug "checking $target"
        if [ -e "$target" ] && ! is_dynajs_file "$target"; then
            warn "leaving $target alone: it does not identify as a DynaJS binary"
            continue
        fi
        if [ -e "$target" ]; then
            step "removing $target"
            if [ -w "$dir" ]; then run rm -f "$target"
            elif command -v sudo >/dev/null 2>&1; then
                note "this needs sudo"
                run sudo rm -f "$target"
            else die "cannot remove $target — no write permission and no sudo; by hand: sudo rm -f $target"; fi
            removed=1
        fi
    done
    if [ "$removed" -eq 1 ]; then
        step "uninstalled."
        note "the build cache at $BUILD_ROOT is left alone; remove it with: rm -rf $BUILD_ROOT"
    else
        warn "no $BINARY_NAME binary found in $PREFIX/bin, $HOME/.local/bin or /usr/local/bin."
    fi
    exit 0
fi

BREW_INSTALLER_URL="${DYNAJS_BREW_INSTALLER:-https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh}"

brew_prefixes() {
    [ -z "${HOMEBREW_PREFIX:-}" ] || printf '%s\n' "$HOMEBREW_PREFIX"
    case "$OS" in
        macos) printf '%s\n%s\n' /opt/homebrew /usr/local ;;
        linux) printf '%s\n%s\n' /home/linuxbrew/.linuxbrew "$HOME/.linuxbrew" ;;
        *)     : ;;
    esac
}

adopt_brew() {
    if command -v brew >/dev/null 2>&1; then
        debug "brew on PATH at $(command -v brew)"
        return 0
    fi
    local p
    while IFS= read -r p; do
        [ -n "$p" ] || continue
        if [ -x "$p/bin/brew" ]; then
            debug "brew at $p/bin/brew is not on PATH; sourcing its shellenv"
            eval "$("$p/bin/brew" shellenv)"
            return 0
        fi
    done <<EOF
$(brew_prefixes)
EOF
    debug "no brew found under: $(brew_prefixes | tr '\n' ' ')"
    return 1
}

in_container() { [ -f /.dockerenv ] || [ -f /run/.containerenv ]; }

install_brew() {
    case "$OS" in
        macos|linux) ;;
        *) warn "Homebrew does not support $UNAME_S."; return 1 ;;
    esac
    if [ "$(id -u)" = "0" ] && ! in_container; then
        warn "Homebrew refuses to install as root. Re-run as a normal user."
        return 1
    fi
    command -v curl >/dev/null 2>&1 || { warn "installing Homebrew needs curl."; return 1; }
    if [ "$OS" = "linux" ] && ! command -v git >/dev/null 2>&1; then
        warn "Homebrew needs git before it can install. Install git first, then re-run."
        return 1
    fi

    info "Installing Homebrew"
    step "$BREW_INSTALLER_URL"
    note "a large, system-wide change, and it will ask for your password"

    local script
    script="$(curl -fsSL "$BREW_INSTALLER_URL" 2>>"$LOG_FILE")" \
        || { warn "could not download the Homebrew installer (curl exit $?) — check your network; tried $BREW_INSTALLER_URL"; return 1; }
    if [ "${#script}" -lt 1000 ]; then
        warn "the Homebrew installer came back short (${#script} bytes); refusing to run it."
        return 1
    fi
    debug "downloaded ${#script} bytes of installer"

    NONINTERACTIVE=1 /bin/bash -c "$script" 2>&1 | tee -a "$LOG_FILE" \
        || { warn "the Homebrew installer failed (exit $?) — the tail of $LOG_FILE names the reason (common: network, disk space, permissions)"; return 1; }
    adopt_brew || { warn "Homebrew installed, but 'brew' is still not on PATH — open a new terminal and re-run."; return 1; }
    step "brew ready: $(brew --version 2>/dev/null | head -1)"
}

PKG_INSTALL=""
detect_pkg_mgr() {
    PKG_INSTALL=""
    # root (a container build, typically) has no sudo to call and needs none
    local su="sudo "
    [ "$(id -u)" -eq 0 ] && su=""
    if   command -v brew   >/dev/null 2>&1; then PKG_INSTALL="brew install"
    elif command -v apt-get>/dev/null 2>&1; then PKG_INSTALL="${su}apt-get install -y"
    elif command -v dnf    >/dev/null 2>&1; then PKG_INSTALL="${su}dnf install -y"
    elif command -v yum    >/dev/null 2>&1; then PKG_INSTALL="${su}yum install -y"
    elif command -v pacman >/dev/null 2>&1; then PKG_INSTALL="${su}pacman -S --noconfirm"
    elif command -v pkg    >/dev/null 2>&1; then PKG_INSTALL="${su}pkg install -y"
    fi
    debug "package manager: ${PKG_INSTALL:-none found}"
}

CC_BIN=""
select_compiler() {
    CC_BIN=""
    local v gv
    if command -v clang >/dev/null 2>&1; then CC_BIN="clang"; fi
    if [ -z "$CC_BIN" ]; then
    for v in 20 19 18 17 16 15 14 13 12; do
        command -v "gcc-$v" >/dev/null 2>&1 && { CC_BIN="gcc-$v"; break; }
    done
    fi
    if [ -z "$CC_BIN" ] && command -v gcc >/dev/null 2>&1; then
        gv="$(gcc --version 2>/dev/null || true)"
        case "$gv" in *clang*) ;; *) CC_BIN="gcc" ;; esac
    fi
    debug "compiler: ${CC_BIN:-none found}"
}

install_dep_hint() {
    case "$PKG_INSTALL" in
        brew*)   echo "$2" ;;
        *apt*)   echo "$3" ;;
        *dnf*|*yum*) echo "$4" ;;
        *pacman*)echo "$5" ;;
        *pkg*)   echo "$6" ;;
        *)       echo "$2" ;;
    esac
}

optional_pkgs() {
    case "$PKG_INSTALL" in
        brew*)       echo "pkg-config sqlite zstd openssl@3.5 brotli" ;;
        *apt*)       echo "pkg-config libsqlite3-dev libzstd-dev libbrotli-dev libssl-dev" ;;
        *dnf*|*yum*) echo "pkgconf-pkg-config sqlite-devel libzstd-devel brotli-devel openssl-devel" ;;
        *pacman*)    echo "pkgconf sqlite zstd brotli openssl" ;;
        *pkg*)       echo "pkgconf sqlite3 zstd brotli openssl" ;;
        *)           echo "" ;;
    esac
}

sqlite_pc() {
    command -v brew >/dev/null 2>&1 || return 0
    printf '%s/lib/pkgconfig' "$(brew --prefix sqlite 2>/dev/null || true)"
}

# What pkg-config sees, at any version (the report says "3.46 is too old" rather than "not found").
sqlite_seen() {
    command -v pkg-config >/dev/null 2>&1 || return 1
    PKG_CONFIG_PATH="${PKG_CONFIG_PATH:+$PKG_CONFIG_PATH:}$(sqlite_pc)" pkg-config --modversion sqlite3 2>/dev/null
}

# The version only when it meets SQLITE_MIN.
sqlite_version() {
    command -v pkg-config >/dev/null 2>&1 || return 1
    PKG_CONFIG_PATH="${PKG_CONFIG_PATH:+$PKG_CONFIG_PATH:}$(sqlite_pc)" pkg-config --atleast-version="$SQLITE_MIN" sqlite3 2>/dev/null \
        && sqlite_seen
}

zstd_version() {
    command -v pkg-config >/dev/null 2>&1 || return 1
    local pc=""
    if command -v brew >/dev/null 2>&1; then
        pc="$(brew --prefix zstd 2>/dev/null || true)/lib/pkgconfig"
    fi
    PKG_CONFIG_PATH="$pc:${PKG_CONFIG_PATH:-}" pkg-config --modversion libzstd 2>/dev/null
}

brotli_version() {
    command -v pkg-config >/dev/null 2>&1 || return 1
    local pc=""
    if command -v brew >/dev/null 2>&1; then
        pc="$(brew --prefix brotli 2>/dev/null || true)/lib/pkgconfig"
    fi
    PKG_CONFIG_PATH="$pc:${PKG_CONFIG_PATH:-}" pkg-config --modversion libbrotlienc 2>/dev/null
}

openssl_pc() {
    command -v brew >/dev/null 2>&1 || return 0
    local f p
    for f in openssl@3.5 openssl@3 openssl; do
        p=$(brew --prefix --installed "$f" 2>/dev/null) && [ -d "$p/lib/pkgconfig" ] || continue
        case "$(PKG_CONFIG_PATH="$p/lib/pkgconfig" pkg-config --modversion openssl 2>/dev/null)" in
            "$OPENSSL_SERIES".*) printf '%s' "$p/lib/pkgconfig"; return 0 ;;
        esac
    done
}

openssl_seen() {
    command -v pkg-config >/dev/null 2>&1 || return 1
    PKG_CONFIG_PATH="$(openssl_pc):${PKG_CONFIG_PATH:-}" pkg-config --modversion openssl 2>/dev/null
}

# The version only when it is on the OPENSSL_SERIES (LTS) line; build.sh refuses any other.
openssl_version() {
    local v; v="$(openssl_seen)" || return 1
    case "$v" in "$OPENSSL_SERIES".*) printf '%s' "$v" ;; *) return 1 ;; esac
}

probe_all() {
    local t0=$SECONDS
    rm -rf "$PROBES_DIR"; mkdir -p "$PROBES_DIR"
    local pids=""
    sqlite_version  >"$PROBES_DIR/sqlite" 2>/dev/null & pids="$pids $!"
    sqlite_seen     >"$PROBES_DIR/sqlite_seen" 2>/dev/null & pids="$pids $!"
    openssl_seen    >"$PROBES_DIR/tls_seen" 2>/dev/null & pids="$pids $!"
    zstd_version    >"$PROBES_DIR/zstd"   2>/dev/null & pids="$pids $!"
    openssl_version >"$PROBES_DIR/tls"    2>/dev/null & pids="$pids $!"
    if [ "$OS" != "macos" ]; then
        brotli_version >"$PROBES_DIR/brotli" 2>/dev/null & pids="$pids $!"
    fi
    local p
    # shellcheck disable=SC2086  # pids is a space-separated pid list
    for p in $pids; do wait "$p" || true; done
    P_SQLITE="$(cat "$PROBES_DIR/sqlite"  2>/dev/null || true)"
    P_ZSTD="$(cat "$PROBES_DIR/zstd"    2>/dev/null || true)"
    P_TLS="$(cat "$PROBES_DIR/tls"      2>/dev/null || true)"
    P_BROTLI="$(cat "$PROBES_DIR/brotli" 2>/dev/null || true)"
    P_SQLITE_SEEN="$(cat "$PROBES_DIR/sqlite_seen" 2>/dev/null || true)"
    P_TLS_SEEN="$(cat "$PROBES_DIR/tls_seen" 2>/dev/null || true)"
    PROBES_FRESH=1
    debug "library probes (parallel) took $(elapsed "$t0")"
}

require_probes()    { [ "$PROBES_FRESH" -eq 1 ] || probe_all; }
invalidate_probes() { PROBES_FRESH=0; }

missing_tools() {
    local m=""
    command -v git  >/dev/null 2>&1 || m="$m git"
    select_compiler
    [ -n "$CC_BIN" ] || m="$m compiler"
    case "$CC_BIN" in gcc*|clang*) ;; *) [ "$WITH_DEPS" -eq 1 ] && m="$m compiler" ;; esac
    printf '%s' "$m"
}

ensure_clt() {
    xcode-select -p >/dev/null 2>&1 && return 0
    warn "the Xcode Command Line Tools are required — they provide clang and git."
    if [ "$WITH_DEPS" -eq 1 ]; then
        info "Requesting the Command Line Tools"
        note "a GUI prompt appears; the download is several hundred MB"
        xcode-select --install 2>/dev/null || true
        die "re-run this script once the Command Line Tools have finished installing."
    fi
    printf '  install them with:  xcode-select --install\n' >&2
    printf '  or re-run this script with --with-deps.\n' >&2
    die "prerequisites missing."
}

install_packages() {
    local what="$1"; shift
    local pkgs="${*# }"
    [ -n "${pkgs// /}" ] || return 0
    step "$what: $PKG_INSTALL $pkgs"
    local rc=0
    # shellcheck disable=SC2086
    run $PKG_INSTALL $pkgs 2>&1 | tee -a "$LOG_FILE" || rc=$?
    invalidate_probes
    if [ "$rc" -ne 0 ]; then
        warn "$what install exited $rc:$pkgs"
        printf '  retry (installed packages are skipped), or run by hand:  %s %s\n' \
            "$PKG_INSTALL" "$pkgs" >&2
    fi
    return "$rc"
}

ensure_deps() {
    adopt_brew || true
    detect_pkg_mgr

    local missing; missing="$(missing_tools)"
    [ "$OS" != "macos" ] || [ -z "$missing" ] || ensure_clt

    require_probes
    local want_sqlite=0 want_tls=0
    [ -n "$P_SQLITE" ] || want_sqlite=1
    [ -n "$P_TLS" ] || want_tls=1
    local want_brotli=0
    [ "$OS" = "macos" ] || [ -n "$P_BROTLI" ] || want_brotli=1

    if [ "$WITH_DEPS" -eq 1 ] &&
       { [ -n "$missing" ] || [ -z "$PKG_INSTALL" ] ||
         [ "$want_sqlite" -eq 1 ] || [ "$want_tls" -eq 1 ] || [ "$want_brotli" -eq 1 ]; }; then
        info "Installing build prerequisites"
        if [ -z "$PKG_INSTALL" ]; then
            if install_brew; then
                detect_pkg_mgr
                invalidate_probes
            else
                warn "continuing without a package manager."
            fi
        fi
        if [ -n "$PKG_INSTALL" ]; then
            local pkgs=""
            case "$missing" in *git*)  pkgs="$pkgs $(install_dep_hint git git git git git git)" ;; esac
            case "$missing" in *compiler*) pkgs="$pkgs $(install_dep_hint gcc gcc gcc gcc gcc gcc)" ;; esac
            install_packages "required" "$pkgs" \
                || die "the required tools could not be installed — run the command printed above by hand, then re-run."
            if [ "$want_sqlite" -eq 1 ] || [ "$want_tls" -eq 1 ] || [ "$want_brotli" -eq 1 ]; then
                install_packages "libraries (SQLite, OpenSSL, zstd, brotli)" "$(optional_pkgs)" \
                    || warn "the library packages failed; SQLite and OpenSSL are built from source below if still missing."
                require_probes
                if [ "$OS" = "macos" ]; then
                    step "brotli via the system libcompression — dyna:compress + CompressionStream codecs built in"
                elif [ -n "$P_BROTLI" ]; then
                    step "brotli $P_BROTLI — dyna:compress + CompressionStream codecs will be built in"
                else
                    warn "libbrotli is still not visible to pkg-config; brotli codecs will be omitted."
                fi
            fi
        fi
        missing="$(missing_tools)"
        if [ "$missing" = " compiler" ] && [ -n "$CC_BIN" ]; then warn "no clang could be installed; building with $CC_BIN."; missing=""; fi
    fi

    [ -z "$missing" ] && { ensure_hard_deps; return 0; }

    warn "missing prerequisites:$missing"
    if [ -n "$PKG_INSTALL" ]; then
        printf '  install them with:  %s git gcc\n' "$PKG_INSTALL" >&2
        printf '  or re-run this script with --with-deps to do it automatically.\n' >&2
    elif [ "$OS" != "macos" ]; then
        printf '  no package manager was found. --with-deps installs Homebrew and uses it.\n' >&2
    fi
    die "prerequisites missing."
}

# Fetch a pinned release into the cache and check its sha256 before anything reads it.
fetch_pinned() {
    local url="$1" sha="$2" out="$3" got
    command -v curl >/dev/null 2>&1 || die "curl is needed to fetch $(basename "$out")."
    step "fetching $url"
    run curl -fsSL -o "$out" "$url" >>"$LOG_FILE" 2>&1 || die "could not fetch $url (see $LOG_FILE)."
    got="$( (sha256sum "$out" 2>/dev/null || shasum -a 256 "$out") | cut -d' ' -f1)"
    [ "$got" = "$sha" ] || { rm -f "$out"; die "$(basename "$out") has sha256 $got, not the pinned $sha; refusing to build it."; }
}

# SQLite from its autoconf amalgamation, STATIC, with the feature set of Homebrew's formula
# (the same flags as docker/build-sqlite.sh; tests/sqlite/test_sqlite_sq_lite_sqlite.js checks the result).
build_sqlite_from_source() {
    local dir="$BUILD_ROOT/sqlite-src"
    rm -rf "$dir"; mkdir -p "$dir"
    fetch_pinned "$SQLITE_URL" "$SQLITE_SHA256" "$dir/$SQLITE_TARBALL"
    step "building SQLite $SQLITE_MIN (static) into $DEPS_PREFIX"
    ( cd "$dir" && tar -xzf "$SQLITE_TARBALL" && cd "${SQLITE_TARBALL%.tar.gz}" \
      && CC="${CC_BIN:-cc}" CC_FOR_BUILD="${CC_BIN:-cc}" \
         CFLAGS="-O2 -fPIC -DSQLITE_ENABLE_API_ARMOR -DSQLITE_ENABLE_STAT4 -DSQLITE_ENABLE_UNLOCK_NOTIFY -DSQLITE_ENABLE_PREUPDATE_HOOK -DSQLITE_ENABLE_PERCENTILE -DSQLITE_ENABLE_MEMORY_MANAGEMENT -DSQLITE_ENABLE_FTS3_PARENTHESIS -DSQLITE_MAX_VARIABLE_NUMBER=250000" \
         ./configure --prefix="$DEPS_PREFIX" --disable-shared --enable-static \
           --fts3 --fts4 --fts5 --rtree --geopoly --session --dbstat --column-metadata \
      && make -j"$JOBS" && make install ) >>"$LOG_FILE" 2>&1 \
        || die "the SQLite build failed (see $LOG_FILE)."
}

# OpenSSL from the pinned 3.5 LTS release, STATIC (no-shared), libraries in $DEPS_PREFIX/lib.
build_openssl_from_source() {
    local dir="$BUILD_ROOT/openssl-src" tgz="openssl-$OPENSSL_VERSION.tar.gz"
    command -v perl >/dev/null 2>&1 || die "building OpenSSL $OPENSSL_VERSION needs perl; install it (or an OpenSSL $OPENSSL_SERIES package) and re-run."
    rm -rf "$dir"; mkdir -p "$dir"
    fetch_pinned "$OPENSSL_URL" "$OPENSSL_SHA256" "$dir/$tgz"
    step "building OpenSSL $OPENSSL_VERSION (static; a few minutes) into $DEPS_PREFIX"
    ( cd "$dir" && tar -xzf "$tgz" && cd "openssl-$OPENSSL_VERSION" \
      && CC="${CC_BIN:-cc}" ./Configure --prefix="$DEPS_PREFIX" --openssldir="$DEPS_PREFIX/ssl" --libdir=lib no-shared no-tests \
      && make -j"$JOBS" && make install_sw ) >>"$LOG_FILE" 2>&1 \
        || die "the OpenSSL build failed (see $LOG_FILE)."
}

# SQLite and OpenSSL 3.5 are hard dependencies: the package manager's copy when it is new enough,
# else the pinned source release (only with --with-deps; without it the install stops here, before
# a build that would refuse anyway).
ensure_hard_deps() {
    require_probes
    if [ -z "$P_SQLITE" ]; then
        [ "$WITH_DEPS" -eq 1 ] || die "SQLite >= $SQLITE_MIN is required; pkg-config sees ${P_SQLITE_SEEN:-none}. Re-run with --with-deps to build the pinned release, or install a newer sqlite3 and put its pkgconfig directory on PKG_CONFIG_PATH."
        warn "SQLite ${P_SQLITE_SEEN:-(none)} does not meet $SQLITE_MIN; building the pinned release."
        build_sqlite_from_source
        invalidate_probes; require_probes
        [ -n "$P_SQLITE" ] || die "SQLite $SQLITE_MIN was built into $DEPS_PREFIX but pkg-config still sees ${P_SQLITE_SEEN:-none}."
    fi
    step "sqlite $P_SQLITE — dyna:sqlite"
    if [ -z "$P_TLS" ]; then
        [ "$WITH_DEPS" -eq 1 ] || die "OpenSSL $OPENSSL_SERIES.x (the LTS line) is required; pkg-config sees ${P_TLS_SEEN:-none}. Re-run with --with-deps to build $OPENSSL_VERSION, or install an OpenSSL $OPENSSL_SERIES package."
        warn "OpenSSL ${P_TLS_SEEN:-(none)} is not on the $OPENSSL_SERIES line; building $OPENSSL_VERSION."
        build_openssl_from_source
        invalidate_probes; require_probes
        [ -n "$P_TLS" ] || die "OpenSSL $OPENSSL_VERSION was built into $DEPS_PREFIX but pkg-config sees ${P_TLS_SEEN:-none}."
    fi
    step "openssl $P_TLS — HTTPS, JWT, AEAD"
}

tool_version() { "$1" --version 2>/dev/null | head -1 || echo "unknown"; }

writable_or_creatable() {
    local d="$1"
    while [ ! -d "$d" ] && [ "$d" != "/" ]; do d="$(dirname "$d")"; done
    [ -w "$d" ]
}

existing_ancestor() {
    local d="$1"
    while [ ! -d "$d" ] && [ "$d" != "/" ]; do d="$(dirname "$d")"; done
    printf '%s' "$d"
}

free_mb() { df -Pk "$(existing_ancestor "$1")" 2>/dev/null | awk 'NR==2 { printf "%d", $4/1024 }'; }

free_space() {
    df -Pk "$(existing_ancestor "$1")" 2>/dev/null | awk 'NR==2 { printf "%.1f GB free on %s", $4/1048576, $6 }'
}

preflight() {
    local missing sqlite zstd tls brotli
    missing="$(missing_tools)"
    require_probes
    sqlite="$P_SQLITE"; zstd="$P_ZSTD"; tls="$P_TLS"; brotli="$P_BROTLI"
    if [ "$OS" = "macos" ]; then brotli="system (libcompression)"; fi

    info "Checking your system"
    item "os" "$(os_pretty) ($UNAME_M)"
    if [ -n "$CC_BIN" ]; then
        item "compiler" "$CC_BIN — $(tool_version "$CC_BIN")"
    else
        item "compiler" "${C_YLW}not found${C_OFF}"
    fi
    if command -v git  >/dev/null 2>&1; then item "git"  "$(tool_version git)"
    else item "git"  "${C_YLW}not found${C_OFF}"; fi
    item "packages" "${PKG_INSTALL:-${C_YLW}no package manager found${C_OFF}}"
    if [ -n "$sqlite" ]; then
        item "sqlite" "$sqlite — required (>= $SQLITE_MIN)"
    else
        item "sqlite" "${C_YLW}${P_SQLITE_SEEN:-not found} — required >= $SQLITE_MIN; --with-deps builds it${C_OFF}"
    fi
    if [ -n "$zstd" ]; then
        item "zstd" "$zstd — dyna:compress + CompressionStream zstandard included"
    else
        item "zstd" "${C_YLW}not found — dyna:compress + CompressionStream zstd will be left out${C_OFF}"
    fi
    if [ -n "$brotli" ]; then
        item "brotli" "$brotli — dyna:compress + CompressionStream brotli included"
    else
        item "brotli" "${C_YLW}not found — dyna:compress + CompressionStream brotli will be left out${C_OFF}"
    fi
    if [ -n "$tls" ]; then
        item "openssl" "$tls — required ($OPENSSL_SERIES LTS line)"
    else
        item "openssl" "${C_YLW}${P_TLS_SEEN:-not found} — required $OPENSSL_SERIES.x; --with-deps builds $OPENSSL_VERSION${C_OFF}"
    fi
    item "jobs" "$JOBS parallel"
    item "cache" "$BUILD_ROOT — $(free_space "$BUILD_ROOT")"

    local free_mb; free_mb="$(free_mb "$BUILD_ROOT")"
    [ -z "$free_mb" ] || [ "$free_mb" -ge 1024 ] || \
        warn "only $free_mb MB free where the build cache lives — the build needs a few hundred MB."

    local bindir; bindir="$(resolve_bindir)"
    if writable_or_creatable "$bindir"; then
        item "install to" "$bindir"
    elif command -v sudo >/dev/null 2>&1; then
        item "install to" "$bindir  ${C_YLW}(needs sudo — you will be asked for your password)${C_OFF}"
    else
        item "install to" "$bindir"
    fi
    if [ "$bindir" != "$PREFIX/bin" ]; then
        note "$PREFIX/bin is not writable and sudo is unavailable, so a per-user prefix was chosen."
    fi

    if [ -x "$bindir/$BINARY_NAME" ]; then
        PREVIOUS_VERSION="$(binary_version "$bindir/$BINARY_NAME")"
        item "replacing" "$PREVIOUS_VERSION"
    else
        item "replacing" "nothing — this is a fresh install"
    fi
    item "source" "$REPO_URL — master, latest commit"
    item "log" "$LOG_FILE"
    local opt=""
    [ "$WITH_SDL" -eq 1 ] && opt="$opt dyna:sdl"
    [ "$WITH_RAYLIB" -eq 1 ] && opt="$opt dyna:raylib"
    [ "$WITH_UI" -eq 1 ] && opt="$opt dyna:ui"
    [ "$WITH_URING" -eq 1 ] && opt="$opt io_uring$([ "$OS" = linux ] || echo " (ignored: Linux-only)")"
    opt="${opt# }"
    item "optional" "${opt:-none (--with-sdl, --with-raylib, --with-ui and --with-uring add them)}"

    if [ "$WITH_DEPS" -eq 1 ]; then
        local todo="$missing"
        [ -n "$PKG_INSTALL" ] || todo="$todo homebrew"
        [ -n "$sqlite" ]      || todo="$todo pkg-config sqlite"
        [ -n "$brotli" ]      || todo="$todo brotli"
        [ -n "$tls" ]         || todo="$todo openssl"
        if [ -n "${todo// /}" ]; then
            note "--with-deps will install:$todo"
        else
            note "--with-deps has nothing to install; everything is already here."
        fi
    elif [ -n "$missing" ] || [ -z "$sqlite" ] || [ -z "$brotli" ] || [ -z "$tls" ]; then
        note "re-run with --with-deps to install what is missing above."
    fi

    case "$0" in
        bash|sh|-bash|-sh|*/bash|*/sh) PIPED=1 ;;
        *) PIPED=0 ;;
    esac
    if [ "$PIPED" -eq 1 ]; then
        note "running from a pipe — pass options after 'bash -s --', e.g."
        note "  curl -fsSL .../install.sh | bash -s -- --prefix \"\$HOME/.local\""
    fi
    debug "SRC_DIR=$SRC_DIR  PREFIX=$PREFIX  OS=$OS  WITH_DEPS=$WITH_DEPS  DRY_RUN=$DRY_RUN"
}

fetch_source() {
    local t0=$SECONDS
    info "Fetching the source"
    debug "wiping any previous tree at $SRC_DIR"
    run rm -rf "$SRC_DIR"
    run mkdir -p "$BUILD_ROOT"

    step "cloning $REPO_URL @ master (the latest commit)"
    run git clone --depth 1 --branch master "$REPO_URL" "$SRC_DIR" >>"$LOG_FILE" 2>&1 \
        || die_log "could not clone $REPO_URL (git exit $?) — check the URL and your network; by hand: git clone --depth 1 --branch master $REPO_URL $SRC_DIR"
    local head; head="$(cd "$SRC_DIR" && git rev-parse --short HEAD)"
    local when; when="$(cd "$SRC_DIR" && git log -1 --format=%cr 2>/dev/null || echo '')"
    step "at commit $head${when:+ ($when)}, in $(elapsed "$t0")"
}

RAYLIB_TAG="6.2"
RAYLIB_COMMIT="02566453880e06bec97f5b8160fa6fe1e98397ca"

brew_pc() {
    command -v brew >/dev/null 2>&1 || return 0
    local p; p=$(brew --prefix --installed "$1" 2>/dev/null) && printf '%s/lib/pkgconfig' "$p"
}

sdl_ok() { PKG_CONFIG_PATH="$(brew_pc sdl3):${PKG_CONFIG_PATH:-}" pkg-config --atleast-version="$SDL3_MIN" sdl3 2>/dev/null; }

# SDL 3 from its release tag, checked against the pinned commit, built with CMake into $DEPS_PREFIX
# (a shared library: SDL loads its video/audio drivers at run time, so the binary keeps an rpath to it).
build_sdl_from_source() {
    local dir="$BUILD_ROOT/sdl3-src" got
    command -v cmake >/dev/null 2>&1 || die "--with-sdl needs cmake to build SDL $SDL3_MIN from source (or an SDL3 >= $SDL3_MIN package)."
    if [ "$OS" = "linux" ] && [ -n "$PKG_INSTALL" ]; then
        install_packages "SDL 3 build dependencies (X11, Wayland, audio)" "$(install_dep_hint "" "" \
            "libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libwayland-dev libxkbcommon-dev wayland-protocols libegl1-mesa-dev libgl1-mesa-dev libasound2-dev libpulse-dev libudev-dev" \
            "libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXi-devel libXScrnSaver-devel libXtst-devel wayland-devel libxkbcommon-devel wayland-protocols-devel mesa-libEGL-devel mesa-libGL-devel alsa-lib-devel pulseaudio-libs-devel systemd-devel" \
            "libx11 libxext libxrandr libxcursor libxi libxss libxtst wayland libxkbcommon wayland-protocols mesa alsa-lib libpulse" "")" \
            || warn "the SDL build dependencies failed to install; the SDL build may fail."
    fi
    rm -rf "$dir"
    step "git clone --depth 1 --branch $SDL3_TAG https://github.com/libsdl-org/SDL.git"
    run git clone --quiet --depth 1 --branch "$SDL3_TAG" https://github.com/libsdl-org/SDL.git "$dir" >>"$LOG_FILE" 2>&1 \
        || die "could not clone SDL $SDL3_TAG (see $LOG_FILE)."
    got=$(git -C "$dir" rev-parse HEAD)
    [ "$got" = "$SDL3_COMMIT" ] || die "SDL tag $SDL3_TAG resolved to $got, not the pinned $SDL3_COMMIT; refusing to build it."
    step "cmake build of SDL $SDL3_MIN into $DEPS_PREFIX"
    ( cd "$dir" && run cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF \
        -DSDL_EXAMPLES=OFF -DCMAKE_INSTALL_PREFIX="$DEPS_PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_INSTALL_RPATH="$DEPS_PREFIX/lib" \
      && run cmake --build build -j "$JOBS" && run cmake --install build ) >>"$LOG_FILE" 2>&1 \
        || die "the SDL build failed (see $LOG_FILE)."
}

raylib_has_wayland() {
    local pc="$1" libdir lib
    libdir=$(PKG_CONFIG_PATH="$pc:${PKG_CONFIG_PATH:-}" pkg-config --variable=libdir raylib 2>/dev/null) || return 1
    for lib in "$libdir"/libraylib.so*; do
        [ -f "$lib" ] || continue
        grep -q "Wayland: " "$lib" 2>/dev/null && return 0
    done
    return 1
}

raylib_ok() {
    local pc
    pc="$(brew_pc raylib)"
    [ -n "${DEPS_PREFIX:-}" ] && pc="$DEPS_PREFIX/lib/pkgconfig:$DEPS_PREFIX/lib64/pkgconfig:$pc"
    [ -n "$RAYLIB_PREFIX" ] && pc="$RAYLIB_PREFIX/lib/pkgconfig:$RAYLIB_PREFIX/lib64/pkgconfig:$pc"
    PKG_CONFIG_PATH="$pc:${PKG_CONFIG_PATH:-}" pkg-config --atleast-version="$RAYLIB_MIN" raylib 2>/dev/null || return 1
    if [ "$OS" = "linux" ] && { [ -n "${WAYLAND_DISPLAY:-}" ] || [ "${XDG_SESSION_TYPE:-}" = "wayland" ]; }; then
        raylib_has_wayland "$pc" || return 1
    fi
    return 0
}

# raylib from its GitHub tag, checked against the pinned commit, built with CMake into $DEPS_PREFIX
# (on Linux, builds both Wayland for Hyprland/Sway/etc. and X11 into bundled GLFW).
build_raylib_from_source() {
    local dir="$BUILD_ROOT/raylib-$RAYLIB_TAG" got
    local prefix="${DEPS_PREFIX:-$dir/prefix}"
    local extra_cmake=""
    command -v cmake >/dev/null 2>&1 || die "--with-raylib needs cmake to build raylib from source (or a raylib >= $RAYLIB_MIN package)."
    if [ "$OS" = "linux" ] && [ -n "$PKG_INSTALL" ]; then
        install_packages "raylib build dependencies (Wayland, X11, OpenGL)" "$(install_dep_hint "" "" \
            "libwayland-dev libxkbcommon-dev wayland-protocols libegl1-mesa-dev libgl1-mesa-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev" \
            "wayland-devel libxkbcommon-devel wayland-protocols-devel mesa-libEGL-devel mesa-libGL-devel libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel" \
            "wayland libxkbcommon wayland-protocols mesa libx11 libxrandr libxinerama libxcursor libxi" "")" \
            || warn "the Wayland/X11/OpenGL development packages failed; the raylib build may fail."
    fi
    [ "$OS" = "linux" ] && extra_cmake="-DGLFW_BUILD_WAYLAND=ON -DGLFW_BUILD_X11=ON"
    rm -rf "$dir"
    step "git clone --depth 1 --branch $RAYLIB_TAG https://github.com/raysan5/raylib.git"
    run git clone --quiet --depth 1 --branch "$RAYLIB_TAG" https://github.com/raysan5/raylib.git "$dir/src" >>"$LOG_FILE" 2>&1 \
        || die "could not clone raylib $RAYLIB_TAG (see $LOG_FILE)."
    got=$(git -C "$dir/src" rev-parse HEAD)
    [ "$got" = "$RAYLIB_COMMIT" ] || die "raylib tag $RAYLIB_TAG resolved to $got, not the pinned $RAYLIB_COMMIT; refusing to build it."
    step "cmake build of raylib $RAYLIB_TAG into $prefix"
    # shellcheck disable=SC2086
    ( cd "$dir/src" && run cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DBUILD_EXAMPLES=OFF \
        $extra_cmake -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_RPATH="$prefix/lib" \
      && run cmake --build build -j "$JOBS" && run cmake --install build ) >>"$LOG_FILE" 2>&1 \
        || die "the raylib build failed (see $LOG_FILE)."
    RAYLIB_PREFIX="$prefix"
    export RAYLIB_PREFIX
}

uring_ok() { pkg-config --exists liburing 2>/dev/null; }

ensure_optional_modules() {
    if [ "$WITH_URING" -eq 1 ] && [ "$OS" != "linux" ]; then
        warn "--with-uring: io_uring is Linux-only; building the default backend on $OS."
        WITH_URING=0
    fi
    if [ "$WITH_URING" -eq 1 ] && ! uring_ok; then
        [ -n "$PKG_INSTALL" ] || die "--with-uring needs liburing, and no package manager was found to install it."
        install_packages "liburing for the io_uring backend" "$(install_dep_hint "" liburing liburing-dev liburing-devel liburing liburing)" || true
        uring_ok || die "--with-uring: liburing is still not visible to pkg-config."
    fi
    [ "$WITH_URING" -eq 1 ] && step "liburing $(pkg-config --modversion liburing) — io_uring backend will be built in"
    if [ "$WITH_SDL" -eq 1 ] && ! sdl_ok; then
        [ -n "$PKG_INSTALL" ] || die "--with-sdl needs SDL 3, and no package manager was found to install it."
        install_packages "SDL 3 for dyna:sdl" "$(install_dep_hint "" sdl3 libsdl3-dev SDL3-devel sdl3 sdl3)" || true
        sdl_ok || build_sdl_from_source
        sdl_ok || die "--with-sdl: SDL >= $SDL3_MIN is still not visible to pkg-config."
    fi
    [ "$WITH_SDL" -eq 1 ] && step "SDL $(PKG_CONFIG_PATH="$(brew_pc sdl3):${PKG_CONFIG_PATH:-}" pkg-config --modversion sdl3) — dyna:sdl will be built in"
    if [ "$WITH_RAYLIB" -eq 1 ] && ! raylib_ok; then
        if [ "$OS" = "macos" ] && command -v brew >/dev/null 2>&1; then
            install_packages "raylib for dyna:raylib" "raylib" || true
        elif [ -n "$PKG_INSTALL" ]; then
            install_packages "raylib for dyna:raylib" "$(install_dep_hint "" raylib libraylib-dev raylib-devel raylib raylib)" || true
        fi
        raylib_ok || build_raylib_from_source
        raylib_ok || die "--with-raylib: raylib >= $RAYLIB_MIN is still not visible to pkg-config."
    fi
    [ "$WITH_RAYLIB" -eq 1 ] && step "raylib $(PKG_CONFIG_PATH="$(brew_pc raylib):${RAYLIB_PREFIX:+$RAYLIB_PREFIX/lib/pkgconfig:$RAYLIB_PREFIX/lib64/pkgconfig:}${PKG_CONFIG_PATH:-}" pkg-config --modversion raylib) — dyna:raylib will be built in"
    return 0
}

build() {
    local t0=$SECONDS
    local bargs="CC=$CC_BIN J=$JOBS WERROR=0"
    [ "$WITH_SDL" -eq 1 ] && bargs="$bargs SDL3=1"
    [ "$WITH_RAYLIB" -eq 1 ] && bargs="$bargs RAYLIB=1"
    [ "$WITH_URING" -eq 1 ] && bargs="$bargs IO_URING=1"
    [ "$DYNA_TIER" = core ] && bargs="$bargs DYNA_TIER=core"
    [ "$WITH_DATA" -eq 1 ] && bargs="$bargs WITH_DATA=1"
    [ "$WITH_NET_EXTRA" -eq 1 ] && bargs="$bargs WITH_NET_EXTRA=1"
    [ "$WITH_MEDIA" -eq 1 ] && bargs="$bargs WITH_MEDIA=1"
    if [ "$WITH_UI" -eq 1 ]; then
        command -v curl >/dev/null 2>&1 || die "--with-ui needs curl to fetch the UI kit's inputs."
        step "fetching dyna:ui's pinned inputs (tools/fetch-ui-deps.sh)"
        ( trap - ERR; cd "$SRC_DIR" && ./tools/fetch-ui-deps.sh >>"$LOG_FILE" 2>&1 ) \
            || die "--with-ui: fetching the UI inputs failed or a checksum did not match (see $LOG_FILE)."
        bargs="$bargs UI=1"
    fi
    local bpc="${RAYLIB_PREFIX:+$RAYLIB_PREFIX/lib/pkgconfig:$RAYLIB_PREFIX/lib64/pkgconfig:}${PKG_CONFIG_PATH:-}"

    info "Building DynaJS with the native standard library"
    step "$bargs ./build.sh release   (a first build is typically 30-90 seconds)"
    debug "build directory: $SRC_DIR"

    ( trap - ERR; cd "$SRC_DIR" && ./build.sh clean >/dev/null 2>&1 ) || true

    if [ "$VERBOSE" -eq 1 ]; then
        debug "streaming build output live"
        local brc=0
        # shellcheck disable=SC2086
        ( trap - ERR; cd "$SRC_DIR" && env $bargs PKG_CONFIG_PATH="$bpc" ./build.sh release 2>&1 | tee -a "$LOG_FILE" ) \
            || brc=$?
        [ "$brc" -eq 0 ] \
            || die "the build failed (exit $brc) after $(elapsed "$t0") — the first 'error:' line above names the failing file; full log: $LOG_FILE"
    else
        # shellcheck disable=SC2086
        ( trap - ERR; cd "$SRC_DIR" && env $bargs PKG_CONFIG_PATH="$bpc" ./build.sh release >>"$LOG_FILE" 2>&1 ) &
        local pid=$! objs=0 spins=0
        while kill -0 "$pid" 2>/dev/null; do
            sleep 2
            spins=$(( spins + 1 ))
            objs="$( { find "$SRC_DIR/.obj/release" -name '*.o' 2>/dev/null || true; } \
                     | wc -l | tr -d ' ')"
            if [ "$QUIET" -eq 1 ]; then :
            elif [ -t 1 ]; then
                printf '\r  %s-%s compiled %s objects (%s)   ' \
                    "$C_GRN" "$C_OFF" "$objs" "$(elapsed "$t0")"
            elif [ $(( spins % 5 )) -eq 0 ]; then
                printf '  - compiled %s objects (%s)\n' "$objs" "$(elapsed "$t0")"
            fi
        done
        [ "$spins" -eq 0 ] || [ "$QUIET" -eq 1 ] || [ ! -t 1 ] || printf '\r%*s\r' 78 ''
        wait "$pid" || die_log "the build failed (build.sh exit $?) after $(elapsed "$t0") — the first 'error:' line in the tail below names the failing file; re-run with --verbose to watch it live."
    fi

    [ -x "$SRC_DIR/$BINARY_NAME" ] \
        || die_log "the build reported success but produced no $BINARY_NAME — the link step likely failed; see the log tail below."
    local size; size="$(du -h "$SRC_DIR/$BINARY_NAME" | cut -f1)"
    step "built $BINARY_NAME ($size) in $(elapsed "$t0")"
}

KNOWN_SHA256_DYNAJS="217e2b7d1803b912208726fc6f9cb143768e9b0671994ad281b67f5549cbd94d"

# The freshly built binary is checked BEFORE it replaces anything: it must
# run, and its SHA-256 known answer must be right. A failure here leaves the
# previously installed binary untouched.
preverify() {
    local built="$SRC_DIR/$BINARY_NAME"
    info "Checking the build"
    run "$built" -e 'print("ok")' >/dev/null 2>&1 \
        || die_log "the built binary does not run (exit $?) — nothing was installed."
    local sha
    sha="$("$built" -e 'import("dyna:hash").then(h => print(h.SHA256Hex("dynajs")))' 2>/dev/null || true)"
    if [ -z "$sha" ]; then
        die_log "the built binary cannot load its native standard library (dyna:hash) — nothing was installed."
    elif [ "$sha" != "$KNOWN_SHA256_DYNAJS" ]; then
        die_log "the built binary computes SHA256(\"dynajs\") = ${sha:0:16}..., not the known answer — nothing was installed."
    fi
    item "self-test" "ok"
}

install_binary() {
    local bindir; bindir="$(resolve_bindir)"
    local use_sudo=0
    info "Installing"
    debug "target directory $bindir"

    if [ ! -d "$bindir" ]; then
        step "creating $bindir"
        mkdir -p "$bindir" 2>/dev/null \
            || { command -v sudo >/dev/null 2>&1 && run sudo mkdir -p "$bindir"; } \
            || die "cannot create $bindir — re-run with --prefix \"\$HOME/.local\""
    fi
    if [ ! -w "$bindir" ]; then
        if command -v sudo >/dev/null 2>&1; then
            use_sudo=1
            note "$bindir needs root; sudo will ask for your password now"
        else
            die "no write permission to $bindir and sudo is unavailable — re-run with --prefix \"\$HOME/.local\""
        fi
    fi

    local dest="$bindir/$BINARY_NAME"
    local staged="$bindir/.$BINARY_NAME.new.$$"
    if [ "$use_sudo" -eq 1 ]; then
        run sudo install -m 0755 "$SRC_DIR/$BINARY_NAME" "$staged" >>"$LOG_FILE" 2>&1 \
            && run sudo mv -f "$staged" "$dest" >>"$LOG_FILE" 2>&1 \
            || die_log "could not install to $dest (install exit $?) — wrong password, or no space left? See the log tail below."
    else
        run install -m 0755 "$SRC_DIR/$BINARY_NAME" "$staged" >>"$LOG_FILE" 2>&1 \
            && run mv -f "$staged" "$dest" >>"$LOG_FILE" 2>&1 \
            || die_log "could not install to $dest (install exit $?; full disk?) — re-run with --prefix \"\$HOME/.local\" if it is not writable."
    fi
    INSTALLED_PATH="$dest"; INSTALLED_BINDIR="$bindir"
    step "$dest"
}

# Each probe has a known answer. A probe that prints anything else is named as
# a failure: a check that silently prints nothing reads as "not applicable".
probe() {
    local label="$1" want="$2" code="$3" got
    got="$("$INSTALLED_PATH" -e "$code" 2>/dev/null || true)"
    if [ "$got" = "$want" ]; then
        item "$label" "ok — $4"
        return 0
    fi
    warn "$label returned '${got:-nothing}', expected '$want' — that module is not working in this build."
    VERIFY_FAILED=$(( VERIFY_FAILED + 1 ))
}

verify() {
    info "Verifying the install"
    VERIFY_FAILED=0

    run "$INSTALLED_PATH" -e 'print("ok")' >/dev/null 2>&1 \
        || die_log "the installed binary does not run (exit $?) — wrong architecture for $UNAME_M? Check with: file $INSTALLED_PATH"
    item "runs" "ok"

    local sha
    sha="$("$INSTALLED_PATH" -e 'import("dyna:hash").then(h => print(h.SHA256Hex("dynajs")))' 2>/dev/null || true)"
    if [ "$sha" = "$KNOWN_SHA256_DYNAJS" ]; then
        item "dyna:hash" "ok — SHA256(\"dynajs\") matches"
    elif [ -n "$sha" ]; then
        die_log "the installed binary computes SHA256(\"dynajs\") = ${sha:0:16}..., not the known answer — a miscompiled or tampered build."
    else
        die_log "the installed binary cannot load its native standard library (dyna:hash)."
    fi

    local uuid
    uuid="$("$INSTALLED_PATH" -e 'import("dyna:uuid").then(u => print(u.v7()))' 2>/dev/null || true)"
    if [[ "$uuid" =~ ^[0-9a-f]{8}-[0-9a-f]{4}-7[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$ ]]; then
        item "dyna:uuid" "ok — $uuid"
    else
        warn "dyna:uuid returned '${uuid:-nothing}', not a version-7 UUID."
        VERIFY_FAILED=$(( VERIFY_FAILED + 1 ))
    fi

    probe "dyna:encoding" "utf-8" \
        'import("dyna:encoding").then(e => print(e.DetectEncoding(new Uint8Array([0x61,0x62]))))' "DetectEncoding"
    probe "dyna:json" "a~1b" \
        'import("dyna:json").then(j => print(j.Pointer.escape("a/b")))' "JSON Pointer escape"
    probe "dyna:file" "3" 'import("dyna:file").then(async f => {
        const out = [];
        for await (const l of f.lines(new Blob(["a\nb\nc"]).stream())) out.push(l);
        print(out.length);
    })' "streaming lines()"
    if [ "$DYNA_TIER" != core ] || [ "$WITH_DATA" -eq 1 ]; then
        probe "dyna:simd" "32" \
            'import("dyna:simd").then(s => print(s.f64Dot(Float64Array.of(1,2,3), Float64Array.of(4,5,6))))' "vector dot product"
        probe "dyna:mmapds" "3" \
            'import("dyna:mmapds").then(s => { const r = new s.RoaringBitmap(); r.add(1); r.add(5); r.add(9); r.add(5); print(r.size); r.close(); })' "RoaringBitmap"
    fi
    probe "dyna:schema" "true false" \
        'import("dyna:schema").then(s => { const m = s.Schema.compile({ $ref: "https://json-schema.org/draft/2020-12/schema" }); print(m.validate({ type: "string" }).valid, m.validate({ type: 1 }).valid); })' "JSON Schema 2020-12 meta-schema"
    probe "extensions" "6 3" 'print([1, 2, 3].sum(), [1, 1, 2, 3].unique().length)' "prototype extensions"
    if [ "$WITH_UI" -eq 1 ]; then
        probe "dyna:ui" "true 1" \
            'import("dyna:ui").then(ui => { const c = new ui.Context({ width: 64, height: 32, clock: "manual" }); c.frame((u) => u.button("ok")); const p = c.pixels(); print(p.length === 64 * 32 * 4, c.stats().frames); c.close(); })' "a frame drawn in memory"
    fi
    if [ -n "${P_TLS:-}" ]; then
        probe "dyna:crypto (TLS)" "true false" \
            'import("dyna:crypto").then(c => { const k = c.Ed25519Generate(), s = c.Ed25519Sign(k.privateKey, "m"); print(c.Ed25519Verify(k.publicKey, "m", s), c.Ed25519Verify(k.publicKey, "n", s)); })' "Ed25519 sign/verify (OpenSSL)"
    fi
    [ "$VERIFY_FAILED" -eq 0 ] \
        || warn "$VERIFY_FAILED module check(s) failed; the binary is installed, but report the lines above with $LOG_FILE."
    return 0
}

path_advice() {
    case ":$PATH:" in
        *":$INSTALLED_BINDIR:"*)
            local found; found="$(command -v "$BINARY_NAME" 2>/dev/null || true)"
            if [ -n "$found" ] && [ "$found" != "$INSTALLED_PATH" ]; then
                warn "another $BINARY_NAME comes first on your PATH:"
                printf '    %s   (this one wins)\n' "$found" >&2
                printf '    %s   (just installed)\n' "$INSTALLED_PATH" >&2
                printf '  Remove the old one, or put %s earlier on PATH.\n' "$INSTALLED_BINDIR" >&2
            fi
            ;;
        *)
            local profile
            case "$(basename "${SHELL:-sh}")" in
                zsh)  profile="$HOME/.zshrc" ;;
                bash) [ "$OS" = "macos" ] && profile="$HOME/.bash_profile" || profile="$HOME/.bashrc" ;;
                fish) profile="$HOME/.config/fish/config.fish" ;;
                *)    profile="your shell profile" ;;
            esac
            printf '\n%s%s is not on your PATH.%s Add it to %s:\n' \
                "$C_YLW" "$INSTALLED_BINDIR" "$C_OFF" "$profile"
            if [ "$(basename "${SHELL:-sh}")" = "fish" ]; then
                printf '    fish_add_path %s\n' "$INSTALLED_BINDIR"
            else
                # shellcheck disable=SC2016  # a literal $PATH is the point
                printf '    export PATH="%s:$PATH"\n' "$INSTALLED_BINDIR"
            fi
            printf '  Until then, run it by its full path: %s\n' "$INSTALLED_PATH"
            ;;
    esac
}

report() {
    local version; version="$(binary_version "$INSTALLED_PATH")"
    printf '\n%s%s%s installed to %s in %s\n' \
        "$C_GRN$C_BOLD" "$version" "$C_OFF" "$INSTALLED_PATH" "$(elapsed)"
    [ -z "$PREVIOUS_VERSION" ] || note "replaced: $PREVIOUS_VERSION"
    path_advice
    printf '\nTry it:\n'
    printf '    %s -e '\''print(1 + 1)'\''\n' "$BINARY_NAME"
    printf '    %s -i%s\n' "$BINARY_NAME" "                      # the REPL"
    printf '    %s -e '\''import("dyna:uuid").then(u => print(u.v7()))'\''\n' "$BINARY_NAME"
    printf '\nDocs: https://github.com/corporatepiyush/dynajs#readme\n'
    printf 'Build log kept at %s\n\n' "$LOG_FILE"
}

phase() { local t0=$SECONDS; "$@"; debug "$1 took $(elapsed "$t0")"; }

main() {
    [ "$QUIET" -eq 1 ] || printf '\n%sDynaJS installer%s\n' "$C_BOLD" "$C_OFF"
    mkdir -p "$BUILD_ROOT"
    : > "$LOG_FILE"
    debug "log started at $LOG_FILE"

    adopt_brew || true
    detect_pkg_mgr
    select_compiler
    phase preflight

    if [ "$DRY_RUN" -eq 1 ]; then
        info "Dry run — stopping here"
        step "nothing was downloaded, installed, or built."
        exit 0
    fi

    if command -v git >/dev/null 2>&1; then
        fetch_source &
        CLONE_PID=$!
        debug "source fetch running in background (pid $CLONE_PID) during the dependency checks"
    fi

    phase ensure_deps
    phase ensure_optional_modules

    if [ -n "$CLONE_PID" ]; then
        debug "waiting for the background source fetch (pid $CLONE_PID)"
        wait "$CLONE_PID" || die "the source fetch failed — the error above is the real one."
        CLONE_PID=""
    else
        phase fetch_source
    fi

    phase build
    phase preverify
    phase install_binary
    phase verify
    phase report
}
main
