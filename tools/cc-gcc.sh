#!/usr/bin/env dash
# Usage: dash tools/cc-gcc.sh   prints the newest GCC: $GCC, else the highest Homebrew gcc-N on macOS (exit 1 when there is none), else gcc.
if [ -n "${GCC:-}" ]; then echo "$GCC"; exit 0; fi
if [ "$(uname -s)" = Darwin ]; then
    best=$(ls /opt/homebrew/bin/gcc-[0-9]* /usr/local/bin/gcc-[0-9]* 2>/dev/null | sort -t- -k2 -n | tail -1)
    [ -n "$best" ] || { echo "cc-gcc: no Homebrew GCC found (brew install gcc)" >&2; exit 1; }
    echo "$best"
else
    echo gcc
fi
