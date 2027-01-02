# Rack agent documentation

Agent-facing documentation for driving a live Rack 2.6.6 document through
MCP, the in-process AngelScript API, and custom group panels.

| Document | What it covers |
| --- | --- |
| [`mcp.md`](mcp.md) | MCP server + `rack-mcp` stdio bridge: setup, client configs, 130 tools, resources, prompts, security, troubleshooting |
| [`scripting-api.md`](scripting-api.md) | Complete AngelScript API reference (713 entries, 23 categories), runtime limits, callbacks |
| [`scripting-api.json`](scripting-api.json) | Machine-readable API manifest captured from `rack://api` / `Document::apiManifest()` |
| [`custom-panels.md`](custom-panels.md) | Custom group panels: `buildPanel`, components, macros/bindings, views, Canvas drawing, offscreen `CanvasImage` render cache, batched `Path` objects, default rendering recipe, events, persistence, debug |
| [`performance.md`](performance.md) | Panel rendering benchmarks: built-in `Panel.drawMs`/`CanvasImage` metrics, before/after results for the three example patches, Path/text/sprites optimization status and remaining ideas |
| [`presentation.md`](presentation.md) | Root patch presentation mode: full-surface responsive interface, F5 toggle, `p.width`/`p.height`, views, persistence, AngelScript + MCP APIs |
| [`audio-analysis.md`](audio-analysis.md) | Real-time audio analysis (`rack.audio`), immutable snapshots (waveform, levels, LUFS including integrated gating, spectrum, spectrogram, stereo), safe SPSC/worker transport and MiniMeters-inspired monitor components |
| [`thumbnails.md`](thumbnails.md) | Patch (`.vcv`) and selection (`.vcvs`) visual thumbnails: storage formats, bounded offscreen rendering, headless fallbacks, retrieval API and tests |
| [`panel-designer.md`](panel-designer.md) | Panel Designer / Layout Builder: design JSON v2 model, drag & drop bindings/macros/views, grid/snap, images/filmstrips, layers, live preview, generated AngelScript, persistence, AngelScript + MCP APIs |
| [`generate_script_api_reference.py`](generate_script_api_reference.py) | Regenerates `scripting-api.md` from `scripting-api.json` and checks every entry has a description |

Example synth patches in [`examples/`](../../examples/README.md) (embedded
AngelScript presentations, `openOnLoad: true` so they open directly in
presentation mode): `model-d.vcv`, `juno-106.vcv`, `oberheim-obx.vcv`.

Script examples in [`res/tools/examples/`](../../res/tools/examples/):

- `hello.as` — model search and printing.
- `inspect_patch.as` — list modules/parameters.
- `build_voice.as` — add Core modules and place them in the Nodal view.
- `on_tick.as` — attached patch event script (`onTick`, enable Autorun).
- `custom_panel.as` — complete custom panel with macros, bindings, Canvas,
  mouse/wheel/key/text callbacks, a cached offscreen scope card and a batched Path waveform.
- `presentation.as` — full-surface root patch presentation interface with
  responsive layout, macro, binding, custom Canvas scope, cached static
  background/grid and batched Path waveform.
- `views_demo.as` — multi-view panel using `addView`/`duplicateView`/`moveView`
  and `viewTarget` navigation.
- `tools_catalog.as` — read-only Tools/Scripts API catalog example.
- `audio_monitor.as` — `rack.audio` example: create a source, enable waveform,
  levels, loudness and spectrum, and print the latest snapshot.

The three example synth patches (`examples/*.vcv`) cache full-panel backdrops
and per-knob static bases in `CanvasImage` sprites, batch knurl/grain/pointer
geometry in `Path` objects and use `textSpaced`; see
[`performance.md`](performance.md) for measured before/after render times and
the default rendering best practices required by the agent skills.

## Quick start for agents

1. **Start Rack** (standalone or VST3 in a DAW). The MCP server is enabled by
   default on `127.0.0.1:37492` (auto-increments if busy); discovery is
   `<Rack user dir>/mcp.json` (macOS default
   `~/Library/Application Support/Rack2/mcp.json`), mode `0600`.
2. **Connect** with an MCP client using the stdio bridge:

   ```json
   {
     "mcpServers": {
       "rack": {
         "command": "/Volumes/T7/Applications/VCV Rack 2 Free.app/Contents/MacOS/rack-mcp"
       }
     }
   }
   ```

   From a source build use `/path/to/Rack/rack-mcp` after `make rack-mcp`.
   If Rack uses a custom `RACK_USER_DIR`, pass
   `["--discovery", "/path/to/userdir/mcp.json"]`.

3. **First calls**: `rack_get_patch`, then `rack_list_models` /
   `rack_resolve_model`, `rack_add_module`, `rack_connect`,
   `rack_set_param`, `rack_get_module`, `rack_save_patch`.
4. **Procedural work**: `rack_run_script` with AngelScript; read
   `rack://api` or [`scripting-api.md`](scripting-api.md) first. Errors and
   timeouts roll back the script's mutations.
5. **Custom panels**: `rack_set_panel` then `rack_get_panel` to verify
   `built:true`; see [`custom-panels.md`](custom-panels.md).
6. **Presentation mode**: attach a root patch interface with
   `rack_set_presentation` (same `buildPanel(Panel@ p)`, use `p.width`/
   `p.height`, no `p.hp`), inspect with `rack_get_presentation`, toggle with
   `rack_set_presentation_active` or F5, and save automatic opening on patch
   load with `rack_set_presentation_open_on_load` (toolbar checkbox /
   `openOnLoad`); see [`presentation.md`](presentation.md).
7. **WYSIWYG panel designer**: design group panels or the root presentation
   without writing AngelScript — open with F6 / presentation Edit pill / `:designer` /
   `rack_open_panel_designer`, or build incrementally with
   `rack_create_panel_design` → `rack_design_add_component` /
   `rack_design_add_macro` / `rack_design_add_binding` / `rack_design_add_view`
   → `rack_get_panel_design` (`built:true`, `synced:true`); switch pages with
   `rack_set_panel_view`; see [`panel-designer.md`](panel-designer.md).
8. **Audio monitors & analysis**: `rack.audio.source(name, moduleId, portId, channelMode)`
   exposes real-time waveform, levels, LUFS, spectrum, spectrogram and stereo
   snapshots to scripts; the same data powers the built-in
   `oscilloscope`/`waveform`/`spectrum`/`spectrogram`/`loudness`/`vu`/
   `stereometer` components in the designer and presentations. Over MCP use
   `rack_audio_source`, `rack_list_audio_sources` and `rack_audio_snapshot`
   (and the `rack_design_*_audio_source` tools for design tap tables). See
   [`audio-analysis.md`](audio-analysis.md).
9. **Tools, scripts, editor & debugger**: Tools live in `<Rack>/tools`
   (bundled examples in `res/tools/examples`), managed by the Tools menu /
   manager (`Ctrl/Cmd+Shift+T`) and **View → Command Palette…**
   (`Ctrl/Cmd+Shift+P`, which also exposes every menu bar command from shared
   `Command`/`MenuSink` definitions).
   Over MCP use `rack_list_tools`, `rack_read_script`/`rack_write_script`/
   `rack_write_new_tool`, `rack_duplicate_tool`, `rack_import_tool`,
   `rack_set_tool_metadata`, `rack_run_tool`, `rack_use_tool`,
   `rack_sync_attached_script`, `rack_save_attached_as_tool` and
   `rack_update_attached_script`; editor/debugger via `rack_editor_state`,
   `rack_editor_apply_edit`, `rack_editor_save`, `rack_editor_check`,
   `rack_editor_debug` (breakpoints, step/continue, stack/locals). See
   [`code-editor.md`](code-editor.md), [`mcp.md`](mcp.md) and the
   `rack-tools` skill.
10. **Interfaces & screenshots**: `rack_get_interface` / `rack_list_interfaces`
    inspect the UI, `rack_navigate` switches between `rack`, `nodal`, `split`,
    `presentation`, `presentation-split`, `designer`, `browser`, `script`,
    `settings` and `tips` (or cycles with `next`/`prev`; Settings pages:
    `appearance`, `interface`, `navigation`, `engine`, `modules`, `library`), and
    `rack_screenshot` returns a PNG of the Rack window only (never the OS
    desktop); see [`mcp.md`](mcp.md#interfaces-and-screenshots).

## Enabling / controlling the MCP server

- UI: **Settings → Modules → MCP server** toggle.
- Console (Script panel): `:mcp`, `:mcp on`, `:mcp off`, `:mcp restart`.
- Environment: `RACK_MCP=on|off`, `RACK_MCP_PORT=<port>` (forces a port and
  enables the server).
- MCP resource `rack://status` / tool `rack_get_patch` show live state.

## Skills

Installable skills live in [`skills/`](../../skills/):

- `skills/rack-mcp/SKILL.md` — connect an MCP client, inspect and edit
  patches, build/debug/rendering-benchmark workflows, safety rules.
- `skills/rack-scripting/SKILL.md` — write/run AngelScript against the
  document model, API discovery, limits/rollback, examples, default panel
  rendering performance rules.
- `skills/rack-custom-panels/SKILL.md` — design, optimize and debug custom
  group panels and root presentation interfaces (WYSIWYG designer, components,
  views, bindings/macros, Canvas, events, persistence, default rendering recipe:
  cached backdrop/component sprites, batched `Path`s, spaced text, `Panel.drawMs`).
- `skills/rack-tools/SKILL.md` — create, organize, run and manage Tools:
  storage, metadata/favorites/recent, Tools manager / Command Palette, patch activation/sync,
  complete `scripts`/`ScriptInfo` API, MCP Tools tools and examples.

They reference the full docs above and the `rack://api` / `rack_call` tools.
Install them by symlinking into your agent skills directory:

```sh
ln -sfn "$PWD/skills/rack-mcp" ~/.agents/skills/rack-mcp
ln -sfn "$PWD/skills/rack-scripting" ~/.agents/skills/rack-scripting
ln -sfn "$PWD/skills/rack-custom-panels" ~/.agents/skills/rack-custom-panels
ln -sfn "$PWD/skills/rack-tools" ~/.agents/skills/rack-tools
# Claude Code (if it uses ~/.claude/skills on this machine)
mkdir -p ~/.claude/skills
ln -sfn "$PWD/skills/rack-mcp" ~/.claude/skills/rack-mcp
ln -sfn "$PWD/skills/rack-scripting" ~/.claude/skills/rack-scripting
ln -sfn "$PWD/skills/rack-custom-panels" ~/.claude/skills/rack-custom-panels
ln -sfn "$PWD/skills/rack-tools" ~/.claude/skills/rack-tools
```

(Here the repository is `/Users/fabrizioduhem/Code/Rack`.)

## Testing

- `python3 adapters/mcp/smoke_test.py` — reproducible direct-TCP and bridge
  smoke test against a running Rack instance (discovery auto-detected or
  `--discovery PATH`; bridge binary `./rack-mcp` or `--bridge PATH`).
- `python3 docs/agent/generate_script_api_reference.py` — regenerates and
  validates the API reference (must report zero undescribed entries).
- `make rack-mcp` — builds the stdio bridge.
- Rack VST3 validation/smokes live in `adapters/vst3/` (`validator`,
  `RackVST3Smoke`, `RackVST3EditorSmoke`).
