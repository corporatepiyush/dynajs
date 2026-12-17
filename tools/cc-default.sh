#!/usr/bin/env dash
# Usage: dash tools/cc-default.sh   prints the C compiler to use: $CC, else clang when it is on PATH, else the answer of tools/cc-gcc.sh. Exit 0.
if [ -n "${CC:-}" ]; then echo "$CC"; exit 0; fi
if command -v clang >/dev/null 2>&1; then echo clang; exit 0; fi
exec sh "$(dirname "$0")/cc-gcc.sh"
