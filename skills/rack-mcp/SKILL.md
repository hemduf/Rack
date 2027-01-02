---
name: rack-mcp
description: "Drive a live VCV Rack 2.6.6 patch through the Rack MCP server and `rack-mcp` stdio bridge: connect MCP clients (Claude Code, Codex, Orca), inspect/edit the Document model (modules, params, cables, subpatches, virtual ports, custom panels, WYSIWYG panel designer layouts/views, root presentation mode with open-on-load, interface navigation and app-window screenshots, scripts, editor, debugger, audio analysis), run AngelScript, optimize/benchmark panel rendering (CanvasImage caches, Path batching, textSpaced, Panel.drawMs), and undo/redo safely. Use when the user asks to build, inspect, optimize, debug or automate a Rack patch via MCP, when MCP tools named rack_* are available, or when configuring the Rack MCP server/bridge."
---

# Rack MCP

Use the running Rack instance through its in-process MCP server (loopback TCP
+ per-process token) via the `rack-mcp` stdio bridge. Every mutation is
validated against the `Document` model, runs on the UI thread, and is undoable
through Rack history.

## When to use

- The user wants to create, inspect, debug or edit a live VCV Rack patch, its
  subpatches/groups, virtual ports, scripts, or custom panels.
- An MCP client exposes `rack_*` tools (e.g. `rack_get_patch`,
  `rack_run_script`, `rack_set_panel`).
- The user needs to configure `rack-mcp`, discovery (`mcp.json`), ports,
  tokens, or troubleshoot an MCP connection.

For full documentation read `docs/agent/mcp.md` (repository root
`/Users/fabrizioduhem/Code/Rack`), the API reference
`docs/agent/scripting-api.md` (713 entries, 23 categories), panel guide
`docs/agent/custom-panels.md`, rendering performance recipe/results
`docs/agent/performance.md`, presentation guide
`docs/agent/presentation.md` and WYSIWYG designer guide
`docs/agent/panel-designer.md` and the `rack-tools` skill. The server exposes
130 tools. Live resources: `rack://guide`, `rack://patch`, `rack://api`,
`rack://scripts`, `rack://tools`, `rack://status`.

## Connection workflow

1. Ensure Rack (standalone or VST3 in a DAW) is running. MCP is enabled by
   default on `127.0.0.1:37492` (auto-increments if busy); discovery is
   `<Rack user dir>/mcp.json` (mode 0600, macOS:
   `~/Library/Application Support/Rack2/mcp.json`).
2. MCP client config points at the bridge:

   ```json
   {
     "mcpServers": {
       "rack": {
         "command": "/Volumes/T7/Applications/VCV Rack 2 Free.app/Contents/MacOS/rack-mcp"
       }
     }
   }
   ```

   Source tree: `make rack-mcp` then `./rack-mcp`. Custom user dir: pass
   `--discovery /path/to/mcp.json` or set `RACK_MCP_DISCOVERY` /
   `RACK_USER_DIR`. `RACK_MCP_WAIT_MS` (default 4000) controls how long the
   bridge waits for Rack.
3. Verify with `rack_get_patch`, `resources/read rack://guide`,
   `resources/read rack://status`, or `python3 adapters/mcp/smoke_test.py`.
4. To control the server: Settings → Modules → **MCP server** toggle or
   console `:mcp`, `:mcp on`, `:mcp off`, `:mcp restart`; env `RACK_MCP=on|off`,
   `RACK_MCP_PORT=<port>`.

## Tool workflow

1. **Inspect first**: `rack_get_patch` (info, view, modules, cables,
   subpatches, virtual ports, attached scripts, audioSources). Use
   `rack_get_module` for parameters/ports, `rack_get_view` for view/focus
   and `rack_get_selection` for selected modules/subpatches
   (`rack_select_modules`, `rack_select_all`, `rack_deselect_all`).
2. **Find models**: `rack_list_models` (queries support words plus `plugin:`,
   `tag:`, `slug:`, `name:`) or `rack_resolve_model` (e.g. `Core:Notes`).
3. **Edit in small steps**: `rack_add_module` (`model` or `plugin`+`slug`,
   optional `x/y/nodalX/nodalY/subpatchId`) → `rack_connect` (output port to
   input port; `replace:true` default) → `rack_set_param` (`value` raw or
   `scaled` 0..1). Verify with `rack_get_module`/`rack_get_patch`.
4. **Organize**: `rack_group_modules`, `rack_ungroup_subpatch`,
   `rack_update_subpatch` (rename/color/collapse),
   `rack_move_modules_to_subpatch`; virtual ports via
   `rack_add_virtual_port`, `rack_add_virtual_port_target`,
   `rack_rename_virtual_port`, `rack_remove_virtual_port`.
5. **Procedural/batch work**: `rack_run_script` with AngelScript. Read the API
   via `rack://api` / `rack_list_script_api` or use the `rack-scripting` skill.
   `privileged:false` by default (no patch save/script writes); `timeoutMs`
   50..10000 (default 1500). Errors/timeouts roll back script mutations.
6. **Custom panels**: `rack_set_panel` (`script` or inline `source`, optional
   `name`/`hp`; script must set `p.hp`), then `rack_get_panel` to check
   `built`/`hp`/`error`; adjust values with `rack_set_panel_value` /
   `rack_get_panel_value`; `rack_reload_panels` after edits; see
   `rack-custom-panels` skill. Script-drawn UIs must apply its
   **default rendering recipe** by default (guarded `CanvasImage` backdrop and
   component sprites, reusable `Path` batches, `textSpaced`, direct fallback).
7. **Root presentation mode**: `rack_set_presentation` (`script` or inline
   `source`, optional `name`; same `buildPanel(Panel@ p)` using `p.width`/
   `p.height`, no `p.hp`), inspect with `rack_get_presentation`
   (`has`/`built`/`active`/`width`/`height`/`error`), values with
   `rack_set_presentation_value` / `rack_get_presentation_value`, toggle view
   with `rack_set_presentation_active` (or F5 in Rack); `rack_reload_panels`
   rebuilds presentation too. `rack_set_presentation_open_on_load` persists
   the toolbar checkbox (`openOnLoad`) so the patch opens directly in
   presentation mode; `rack_get_presentation` reports `activeView`, `views`,
   `viewCount`, `width`, `height`, `openOnLoad`, `built`/`error`; group panels
   report `activeView`/`views`/`viewCount` in `rack_get_panel`; see
   `docs/agent/presentation.md`.
   The same default rendering recipe applies to presentation scripts.
8. **WYSIWYG panel designer**: `rack_get_panel_design` /
   `rack_create_panel_design` / `rack_set_panel_design` (full JSON object or
   string), then granular `rack_design_add_component` / `_update_component` /
   `_remove_component`, `rack_design_add_macro` / `_update_macro` /
   `_remove_macro`, `rack_design_add_binding` / `_update_binding` /
   `_remove_binding`, `rack_design_add_view` / `_rename_view` / `_remove_view`,
   `rack_design_update` (panel metadata/HP/canvas), plus assets/layers
   (`rack_design_add_asset`/`_remove_asset`, `rack_design_move_layer`,
   `rack_design_duplicate_component`/`_duplicate_view`/`_move_view`) and
   audio taps (`rack_design_add_audio_source`/`_update_audio_source`/
   `_remove_audio_source`). Target defaults to root `presentation`; pass
   `target:"panel", subpatchId` for group panels. Verify with
   `rack_get_panel_design` (`built:true`, `synced:true`, `activeView`, `error`
   absent), switch pages with `rack_set_panel_view`, open/close the overlay
   with `rack_open_panel_designer` / `rack_close_panel_designer`; see
   `docs/agent/panel-designer.md`.
9. **Persistence/history**: `rack_save_patch` (current or given path),
   `rack_load_patch` (destructive), `rack_undo` / `rack_redo`.
10. **Monadic groups**: `rack_monad_list` / `rack_monad_get` inspect
    same-model groups (readable names, leader, shared mask, output sync);
    `rack_monad_create` / `rack_monad_create_from_selection` / `rack_monad_join` /
    `rack_monad_rename` / `rack_monad_unlink` / `rack_monad_set_param_shared` /
    `rack_monad_set_shared_params` / `rack_monad_set_sync_outputs` mutate them
    undoably. See `docs/monadic_modules.md`.
11. **Tools & scripts**: Tools live in `<Rack>/tools` (examples in
    `res/tools/examples`), managed by the Tools menu/manager
    (`Ctrl/Cmd+Shift+T`) and **View → Command Palette…** (`Ctrl/Cmd+Shift+P`).
    Catalog: `rack_list_tools` (tools/examples/metadata/recent/attached),
    `rack_list_scripts`, `rack_read_script` (`builtin:true` for examples).
    Create/manage: `rack_write_script`, `rack_write_new_tool`,
    `rack_copy_example_script`, `rack_duplicate_tool`, `rack_import_tool`,
    `rack_set_tool_metadata`, `rack_rename_script`, `rack_delete_script`.
    Run/use: `rack_run_tool` (unprivileged default), `rack_use_tool`.
    Patch: `rack_attach_script` (`autorun`), `rack_detach_script`,
    `rack_update_attached_script` (enable/disable/autorun, validates on enable),
    `rack_sync_attached_script`, `rack_save_attached_as_tool`. See the
    `rack-tools` skill and resource `rack://tools`. Editor buffers:
    `rack_editor_state`/`_diagnostics`/`_check`/`_open`/`_apply_edit`/`_save`;
    debugger: `rack_editor_debug` (`start` with breakpoints, `continue`,
    `stepOver`, `stepInto`, `stepOut`, `stop`, `state`) — `rack_editor_state`
    reports `debugActive`, `debugLine` and `breakpoints`.
12. **Audio analysis**: `rack_list_audio_sources`, `rack_audio_source`
   (`create`/`configure`/`release`/`reset` for waveform, levels, loudness,
   spectrum, spectrogram, stereo) and `rack_audio_snapshot` (summaries plus
   optional downsampled arrays capped by `maxPoints`); see
   `docs/agent/audio-analysis.md`.
13. **Example patches**: repository `examples/model-d.vcv`, `juno-106.vcv`,
   `oberheim-obx.vcv` embed presentations with `openOnLoad:true`; load with
   `rack_load_patch({path:".../examples/oberheim-obx.vcv"})`. They are the
   reference optimized panels (backdrop + per-knob `CanvasImage` sprites,
   batched `Path` ridges/grain/pointers, `textSpaced`, measured `Panel.drawMs`).
14. **Rendering optimization/benchmarking**: for any script-drawn panel or
   presentation, apply the default rendering recipe in `rack-custom-panels` /
   `docs/agent/performance.md` before reporting done. Measure using built-in
   `Panel.drawMs` (last completed panel draw, excludes swap/vsync) and
   `CanvasImage.lastRenderMs`/`renderCount`/`blitCount`: accumulate `drawMs`
   after ~30 warmup frames (see accumulator in `docs/agent/custom-panels.md`),
   confirm static caches show `renderCount == 1` with growing `blitCount`, and
   compare before/after `Panel.drawMs` averages rather than FPS. If
   `renderCount` keeps rising, find the invalidation/theme color in cached
   layers; if `drawMs` is high, check for per-segment Canvas loops,
   per-character text, per-frame allocations or uncached static artwork.
15. **Interfaces & screenshots**: `rack_get_interface` / `rack_list_interfaces`
   inspect the live UI; `rack_navigate` switches to `rack`, `nodal`, `split`,
   `presentation`, `presentation-split`, `designer`, `browser`, `script`,
   `settings` or `tips` (alias or `next`/`prev` cycle), with optional `tab`
   (Scripting console/editor; tools/patch/this-patch open the Tools manager),
   `view` (presentation page), `page`
   (Settings: appearance/interface/navigation/engine/modules/library) and
   `subpatchId`/`designerTarget` (Panel Designer);
   `interface`, `name` and `target` are interface keys. `designer` on a
   script-authored panel falls back to the Script editor (`fallback:true`,
   `interface:"script"`).
   `rack_screenshot` captures only the VCV Rack window framebuffer as PNG
   (never the OS desktop) at window pixel size, max 24 Mpx; response carries
   metadata text, MCP image content (when `includeData`, default true) and
   `structuredContent`; optional `path` saves the PNG. Warm captures take
   ~0.5 s. Script equivalents: `rack.get_interface()`/`rack.currentInterface`,
   `rack.interfaces()`,
   `rack.navigate(target, tab="", view="", page=-1, subpatchId=0, designerTarget="")`,
   `rack.setInterface(target)`, `rack.screenshot([path])`;
   panel callbacks refuse navigation and screenshots.

Useful prompts: `rack_build_patch` (`goal`) and `rack_debug_patch`
(`problem`).

## Safety rules

- Work incrementally and verify results after mutations; report what changed.
- Destructive tools: `rack_remove_module`, `rack_disconnect_cable`,
  `rack_disconnect_port`, `rack_ungroup_subpatch`,
  `rack_remove_virtual_port`, `rack_clear_panel`, `rack_clear_presentation`,
  `rack_delete_script`, `rack_detach_script`, `rack_load_patch`,
  `rack_design_remove_component`/`_remove_macro`/`_remove_view`/`_remove_asset`/
  `_remove_audio_source`, `rack_audio_source` (`action:"release"`),
  `rack_set_panel_design`/`rack_create_panel_design` (replace an existing
  design/source; script-authored panels are only replaced by explicit call),
  `rack_editor_save` (writes a user script or applies panel/presentation
  source).
  Prefer undoable steps and confirm with the user before loading/replacing a
  patch or replacing a hand-written panel/presentation. Design mutations are
  undoable with `rack_undo`/`rack_redo`.
- Never expose the token or port beyond the local machine; the server is
  loopback-only and token-authenticated. Do not try to bypass
  `privileged:false` with shell tricks; use explicit tools instead.
- Scripts are time-limited and memory-limited (64 MB, 128 KB stack, 20000 API
  calls); avoid heavy loops in `onTick`/panel draw callbacks. Panel and
  presentation scripts must follow the default rendering recipe: cache static
  backdrop/component bases in `CanvasImage`, batch repeated geometry in
  reusable `Path`s, use `textSpaced`, keep theme-dependent chrome dynamic, and
  keep a `valid`-checked direct fallback for larger surfaces/framebuffer errors.
- If Rack shows a modal dialog (e.g. safe-mode missing modules), the UI thread
  is blocked and MCP calls stall; dismiss it or relaunch with clean settings.

## Troubleshooting quick reference

| Symptom | Check |
| --- | --- |
| no discovery / bridge timeout | Rack running? MCP enabled? correct user dir? `RACK_USER_DIR`/`--discovery`; `rack://status` |
| auth denied | stale `mcp.json` or wrong token — `:mcp restart` (new token per start) |
| port busy | auto-increments; fixed ports use `RACK_MCP_PORT`; check `:mcp`/`rack://status` |
| `rack_get_panel.built:false` | read `error`: missing `p.hp`, compile error, duplicate names, timeout |
| `rack_get_panel_design` `built:false` / `synced:false` | read `error`/console `[panel]`/`[presentation]`; invalid generated script (duplicate names, missing view) or `panelSource` edited outside the designer — fix design in designer or design tool; `synced:false` regenerates on next design edit |
| `rack_set_panel_view` error | view not defined in that panel/presentation; check `design.views[].name` / `p.addView` |
| slow panel/presentation or high `Panel.drawMs` | apply default rendering recipe; verify static `CanvasImage`s have `renderCount == 1` and rising `blitCount`; look for `themeColor` in cached layers, per-character text loops, per-segment `line` loops or allocations in draw |
| script `ok:false` | inspect `error`/`output`; transactional rollback occurred; check API in `rack://api` |

Full tool table, resources, prompts, protocol and troubleshooting:
`docs/agent/mcp.md`.
