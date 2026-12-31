# Rack MCP bridge

`rack-mcp` is a stdio MCP server that discovers the running Rack instance via
`<Rack user dir>/mcp.json` (or `RACK_MCP_DISCOVERY` on this platform /
`RACK_MCP_PORT` + `RACK_MCP_TOKEN`), authenticates to the in-process Rack MCP
server on `127.0.0.1`, and relays newline-delimited JSON-RPC 2.0 between
stdin/stdout and TCP.

```sh
make rack-mcp
./rack-mcp --help
```

Client configuration (Claude Code, Codex, Orca, generic MCP JSON) and the
complete tool/resource/prompt reference live in
[`docs/agent/mcp.md`](../../docs/agent/mcp.md). Quick smoke test against a
running Rack:

```sh
python3 adapters/mcp/smoke_test.py
# custom user dir / bridge path:
python3 adapters/mcp/smoke_test.py --discovery /path/to/mcp.json --bridge ./rack-mcp
```

Options: `--discovery PATH`, `--port PORT`, `--token TOKEN`, `--help`,
`--version`. Environment: `RACK_MCP_DISCOVERY`, `RACK_MCP_PORT`,
`RACK_MCP_TOKEN`, `RACK_MCP_WAIT_MS` (default 4000 ms).
