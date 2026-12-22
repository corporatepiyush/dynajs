#!/usr/bin/env bash
cd "$(dirname "$0")/../.." || exit 1
grep -rlE "[A-Za-z0-9_]\.js" tests --include="*.c" | while read -r c; do
  d=$(dirname "$c")
  grep -ohE "[A-Za-z0-9_./-]+\.js" "$c" | while read -r p; do
    case "$p" in tests/*) ;; *) p="$d/$p";; esac
    [ -f "$p" ] && printf '%s\n' "$p"
  done
done | LC_ALL=C sort -u
