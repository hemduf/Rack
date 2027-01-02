#!/bin/sh
# Multi-instance MCP discovery / rack-mcp selection test.
set -eu
RACK_MCP_BIN="${1:-./rack-mcp}"
DIR="$(mktemp -d /tmp/rack-mcp-test-XXXXXX)"
trap 'rm -rf "$DIR"' EXIT INT TERM
mkdir -p "$DIR/user"
printf '%s\n' '{"version":1,"server":"Rack MCP","port":41001,"token":"tokA","pid":111,"instanceId":"instA"}' > "$DIR/user/mcp-111-instA.json"
printf '%s\n' '{"version":1,"server":"Rack MCP","port":41002,"token":"tokB","pid":111,"instanceId":"instB"}' > "$DIR/user/mcp-111-instB.json"
printf '%s\n' '{"version":1,"server":"Rack MCP","port":41003,"token":"tokC","pid":222,"instanceId":"instC"}' > "$DIR/user/mcp-222-instC.json"
printf '%s\n' '{"version":1,"server":"Rack MCP","port":41000,"token":"tok0","pid":100,"instanceId":"standalone"}' > "$DIR/user/mcp.json"

# Default scan returns mcp.json plus every per-instance discovery file.
OUT="$(RACK_USER_DIR="$DIR/user" "$RACK_MCP_BIN" --list)"
COUNT="$(printf '%s\n' "$OUT" | grep -c '"instanceId"')"
[ "$COUNT" -eq 4 ] || { echo "expected 4 discovery files, got $COUNT: $OUT" >&2; exit 1; }
printf '%s\n' "$OUT" | grep -q '"instanceId":"instA"' || { echo "missing instA" >&2; exit 1; }
printf '%s\n' "$OUT" | grep -q '"instanceId":"instB"' || { echo "missing instB" >&2; exit 1; }
printf '%s\n' "$OUT" | grep -q '"instanceId":"instC"' || { echo "missing instC" >&2; exit 1; }

# Deterministic selection by instanceId.
OUT_A="$(RACK_USER_DIR="$DIR/user" "$RACK_MCP_BIN" --list --instance instA)"
COUNT_A="$(printf '%s\n' "$OUT_A" | wc -l | tr -d ' ')"
[ "$COUNT_A" -eq 1 ] || { echo "instance filter returned $COUNT_A entries" >&2; exit 1; }
printf '%s\n' "$OUT_A" | grep -q '"port":41001' || { echo "wrong selected port for instA" >&2; exit 1; }
OUT_PID="$(RACK_USER_DIR="$DIR/user" "$RACK_MCP_BIN" --list --instance 222)"
printf '%s\n' "$OUT_PID" | grep -q '"instanceId":"instC"' || { echo "pid selection failed" >&2; exit 1; }

# Explicit RACK_MCP_DISCOVERY=mcp.json without exact file scans suffixed siblings.
rm -f "$DIR/user/mcp.json"
OUT_ENV="$(RACK_MCP_DISCOVERY="$DIR/user/mcp.json" "$RACK_MCP_BIN" --list)"
COUNT_ENV="$(printf '%s\n' "$OUT_ENV" | grep -c '"instanceId"')"
[ "$COUNT_ENV" -eq 3 ] || { echo "suffixed sibling scan returned $COUNT_ENV entries: $OUT_ENV" >&2; exit 1; }

# Missing discovery returns non-zero cleanly.
if RACK_USER_DIR="$DIR/empty" "$RACK_MCP_BIN" --list >/dev/null 2>&1; then
	echo "expected failure with no discovery files" >&2
	exit 1
fi
echo "mcp discovery tests passed"
