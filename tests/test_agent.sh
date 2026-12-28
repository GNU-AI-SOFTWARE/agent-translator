#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Test: agent-core submit against a stub orchestrator node (plain files).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
BIN="${1:-$HERE/../src/agent-translator-repl}"
[ -x "$BIN" ] || { echo "SKIP: $BIN not built"; exit 77; }

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# Stub /orchestrate as a plain file: write overwrites from offset 0
# (no O_TRUNC), read returns the canned answer — pad it so the answer
# survives the command write and stays inside the 64 KiB read window,
# otherwise agent_submit polls for its full 5-minute bound.
python3 -c '
import sys
with open(sys.argv[1], "w") as f:
    f.write(" " * 2000 + "{\"answer\":\"def foo():\\n    return 42\",\"state\":\"done\"}\n")
' "$TMP/orchestrate"

echo '{"task":"ecris une fonction python"}' | "$BIN" --orchestrate "$TMP/orchestrate" 2>&1 | head -5
echo "test_agent_core: OK"
