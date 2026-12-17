#!/usr/bin/env bash
# Usage: bash tools/agent/extract_t262_fails.sh LOG   (LOG = a run-test262 output)
# Prints the sorted "unexpected error" / "strict mode" failure lines with the volatile parts removed (through ./dynajs -p), the pin format of t262_gate.sh.
D="$(dirname "$0")/../../dynajs"
"$D" -p -e '$_ = $_.replace(/[.\-!]+/g, "")' "$1" | grep -E "unexpected error|strict mode" \
  | "$D" -p -e '$_ = $_.replace(/(:\d+: (?:strict mode: )?unexpected error:)[^\n]*/, "$1")' | sort
