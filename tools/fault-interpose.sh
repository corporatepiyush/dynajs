#!/usr/bin/env dash
# sh tools/fault-interpose.sh [OUT] -- build the libc fault-injection interposer (usage: tools/fault-interpose.c header) and print its path.
# Default OUT is <repo>/.obj/fault-interpose.dylib (macOS) or .so; rebuilt only when missing or older than the source. Exit 1: no compiler.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(dirname "$HERE")
SRC=$HERE/fault-interpose.c
if [ "$(uname)" = Darwin ]; then EXT=dylib; else EXT=so; fi
OUT=${1:-$ROOT/.obj/fault-interpose.$EXT}
if [ -f "$OUT" ] && [ "$OUT" -nt "$SRC" ]; then
    echo "$OUT"
    exit 0
fi
CCB=${CC:-}
[ -n "$CCB" ] || CCB=$(command -v clang || command -v cc || command -v gcc || true)
[ -n "$CCB" ] || { echo "fault-interpose: no C compiler" >&2; exit 1; }
mkdir -p "$(dirname "$OUT")"
TMP=$OUT.$$.tmp
trap 'rm -f "$TMP"' EXIT
if [ "$(uname)" = Darwin ]; then
    "$CCB" -std=gnu17 -O1 -Wall -Wextra -Werror -dynamiclib -o "$TMP" "$SRC"
else
    "$CCB" -std=gnu17 -O1 -Wall -Wextra -Werror -shared -fPIC -o "$TMP" "$SRC" -ldl
fi
mv -f "$TMP" "$OUT"
echo "$OUT"
