# Rack MCP server and `rack-mcp` bridge

Rack embeds a local **Model Context Protocol (MCP)** server directly inside the
live `Document` model. External agents (Claude Code, Codex, Orca, any MCP
client) talk to the running Rack standalone/VST3 instance and can inspect and
edit the patch, manage subpatches/virtual ports, attach scripts and custom
panels, run AngelScript, and undo/redo through Rack history.

- Transport: TCP on `127.0.0.1` only, newline-delimited JSON-RPC 2.0.
- Bridge: `rack-mcp` is a small stdio MCP server that discovers the running
  Rack process, authenticates, and relays stdin/stdout to the TCP endpoint.
- Everything executes on Rack's UI thread inside the `Document` transaction
  model: mutations are validated and undoable (including monadic
  link/mask/sync changes via `MonadChange` snapshots), and script runs roll
  back on error or timeout.

## Quick start

1. Build the bridge (once) and start Rack:

   ```sh
   make rack-mcp
   # launch Rack (standalone app or the installed VST3 in your DAW)
   ```

   The installed standalone app includes `/Applications/VCV Rack 2 Free.app/Contents/MacOS/rack-mcp`
   (in this workspace: `/Volumes/T7/Applications/VCV Rack 2 Free.app/Contents/MacOS/rack-mcp`).

2. Verify discovery: Rack writes `<Rack user dir>/mcp.json` (mode `0600`):

   ```json
   {
     "version": 1,
     "server": "Rack MCP",
     "transport": "tcp",
     "host": "127.0.0.1",
     "port": 37492,
     "token": "…32 hex chars…",
     "pid": 12345,
     "patchPath": "",
     "startedAt": "2026-12-31 10:55:07 +0100"
   }
   ```

   Default user dir on macOS: `~/Library/Application Support/Rack2/`.
   Override with `RACK_USER_DIR` (Rack and `rack-mcp` both honor it).

3. Register the bridge with your MCP client. Claude Code example:

   ```sh
   claude mcp add rack -- /Volumes/T7/Applications/"VCV Rack 2 Free.app"/Contents/MacOS/rack-mcp
   ```

   Generic `mcpServers` JSON:

   ```json
   {
     "mcpServers": {
       "rack": {
         "command": "/Volumes/T7/Applications/VCV Rack 2 Free.app/Contents/MacOS/rack-mcp",
         "env": { "RACK_MCP_WAIT_MS": "8000" }
       }
     }
   }
   ```

   Codex `~/.codex/config.toml`:

   ```toml
   [mcp_servers.rack]
   command = "/Volumes/T7/Applications/VCV Rack 2 Free.app/Contents/MacOS/rack-mcp"
   ```

   If Rack runs with a custom `RACK_USER_DIR`, pass the discovery path to the
   bridge in the client config:

   ```json
   {
     "command": "…/rack-mcp",
     "args": ["--discovery", "/path/to/userdir/mcp.json"]
   }
   ```

## Enabling, ports and discovery

- Enabled by default (`settings::mcpEnabled = true`) on port `37492`
  (`settings::mcpPort`). If the port is busy the server increments until it
  binds (`37493`, `37494`, …); the actual port is written to `mcp.json`.
- Environment overrides, read at server start/restart:
  - `RACK_MCP=on|off|1|0|true|false` — force enabled/disabled.
  - `RACK_MCP_PORT=37555` — force a port and enable the server (`0` = any free
    port; still written to discovery).
- UI: **Settings → Modules → MCP server** toggle.
- Console (Script panel): `:mcp` prints status, discovery path and token;
  `:mcp on`, `:mcp off`, `:mcp restart`.
- Discovery path: `<user dir>/mcp.json`, written atomically (`.tmp` +
  rename) and removed on clean shutdown. A killed process can leave a stale
  file; the bridge retries until `RACK_MCP_WAIT_MS` (default `4000` ms) and
  reports a clear error if no live endpoint answers.
- Only one server owns the discovery file per Rack user dir. Multiple
  instances should use distinct `RACK_USER_DIR`/`RACK_MCP_PORT` and bridge
  `--discovery` arguments.

## Bridge CLI

```
rack-mcp [--discovery PATH] [--port PORT] [--token TOKEN] [--help] [--version]
```

- `--discovery PATH`: discovery JSON path (default: `RACK_MCP_DISCOVERY`,
  then `RACK_USER_DIR/mcp.json`, then the platform Rack2 user dir).
- `--port` / `--token`: skip discovery for the endpoint; still read from
  discovery when not provided (`RACK_MCP_PORT`, `RACK_MCP_TOKEN`).
- `RACK_MCP_WAIT_MS`: how long to wait for the Rack server to appear and
  accept authentication before failing (default 4000 ms).
- The bridge forwards each newline-delimited JSON-RPC message verbatim,
  reconnects once if the socket closes, and exits cleanly when stdin closes.
- Authentication is the first line on the TCP socket every time:
  client sends `{"rackAuth":"<token>"}`, server replies `{"rackAuth":"ok"}`
  or `{"rackAuth":"denied"}` and closes. Bad tokens are rejected; connections
  that do not authenticate within the timeout are dropped.

## Protocol surface

Supported MCP methods (protocol version `2025-06-18`, echoing the client's
requested version):

- `initialize` → server info `Rack MCP`/`2.6.6`, capabilities `tools`,
  `resources` (no subscribe), `prompts`.
- `notifications/initialized`, `notifications/cancelled`.
- `ping` → `{}`.
- `tools/list`, `tools/call`.
- `resources/list`, `resources/templates/list`, `resources/read`.
- `prompts/list`, `prompts/get`.

`tools/call` returns standard MCP content: `content: [{type:"text", text}]`
plus `structuredContent` when the result is a JSON object, and `isError`.
Most tools return a JSON text payload (parse it). Tool execution errors are
returned as `isError: true` with a message; unknown tools/invalid JSON-RPC
params return a JSON-RPC `error` object.

## Tools (130)

Arguments marked `?` are optional. `moduleId`, `subpatchId`, `cableId`,
`virtualPortId` are numeric ids from `rack_get_patch` / `rack_get_module` /
`rack_get_subpatch`. Port/parameter arguments accept a name, label or integer
index.

### Patch and view

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_get_patch` | *(none)* | Return the complete document snapshot: patch info, view state, modules, cables, subpatches, virtual ports, attached scripts, custom panel values and root presentation info. |
| `rack_get_view` | *(none)* | Return current view mode, focus subpatch, selected module/subpatch ids and selection counts. |
| `rack_get_selection` | `detailed:bool?` | Return the current selection with selected module ids/details, selected subpatch ids/details, counts and `hasSelection`. |
| `rack_set_view_mode` | `mode:num` | Switch between Eurorack (0), Nodal (1) and Split (2). |
| `rack_focus_subpatch` | `subpatchId:num` | Navigate into a subpatch (0 returns to root). |
| `rack_fit_view` | *(none)* | Zoom/fit the current view to the modules. |
| `rack_select_modules` | `moduleIds:ids[]` | Replace selection with the given module ids. |
| `rack_deselect_all` | *(none)* | Clear module and subpatch selection. |
| `rack_select_all` | *(none)* | Select all root modules in the current view. |

### Interfaces and screenshots

Canonical interface ids: `rack`, `nodal`, `split`, `presentation`,
`presentation-split`, `designer`, `browser`, `script`, `settings`, `tips`.
`rack_navigate` also accepts aliases and `next`/`prev` to cycle; `launcher` opens the global Command Palette (also **View → Command Palette…**, `Ctrl/Cmd+Shift+P`), and `tools` opens the Tools manager.
When the Module Browser is pinned as a docked sidebar (`browserPinned: true`),
it stays visible alongside the workspace and the active interface remains
`rack`/`nodal`/`split`; the `browser` interface id refers to the modal overlay.

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_get_interface` | *(none)* | Return current top-level interface, view mode, presentation state/view, designer/browser/Script/Settings/Tips visibility, `browserVisible`/`browserPinned`, active Settings page (`settingsPage`, `settingsPageIndex`) and available interfaces. |
| `rack_list_interfaces` | *(none)* | List all top-level interfaces with id, label, description, availability, aliases and active state. |
| `rack_navigate` | `interface\|name\|target` (id, alias, `next`/`prev`) `tab? view? page? subpatchId? designerTarget?` | Switch the live UI; `interface`, `name` and `target` are accepted interface keys, `tab` selects Scripting tabs (`console`/`editor`); `tools`/`patch`/`this-patch` (legacy `library`) open the Tools manager, `view` a presentation page, `page` Settings pages (`appearance`/`interface`/`navigation`/`engine`/`modules`/`library`; aliases `nav`, `camera`, `audio`, `audio-engine`, `libraries`, `providers`, `provider`, `plugins`, `updates`), `subpatchId`/`designerTarget` the Panel Designer target. Returns the updated interface state (`target`, `fallback`). Navigating to `designer` on a script-authored panel falls back to the Script editor with `fallback:true` and `interface:"script"`. |
| `rack_screenshot` | `path? includeData:bool?` | Capture only the VCV Rack window framebuffer as PNG (never the OS desktop), up to 24 megapixels. Returns metadata text plus MCP `image` content when `includeData` (default true) and `structuredContent`; `path` saves the PNG. |
| `rack_get_patch_thumbnail` | `path? includeData:bool?` | Return the visual thumbnail of the current patch (modules and cables, no UI chrome) as a bounded PNG, or read the archived `thumbnail.png`/legacy `screenshot.png` from a `.vcv` `path` without loading the patch. Returns metadata text plus MCP `image` content when `includeData` (default true) and `structuredContent`. Read-only. |
| `rack_get_selection_thumbnail` | `source?:current|file|clipboard` (`current` default) `path? includeData:bool?` | Return a bounded PNG thumbnail of the current module selection (`current`), a `.vcvs` file (`file`, `path` required), or selection JSON on the clipboard (`clipboard`). Same result format as `rack_screenshot`. Read-only. |

### Models and modules

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_list_models` | `query? limit:num?` | Search installed module models. Query supports words and filters plugin:, tag:, slug:, name:. |
| `rack_resolve_model` | `query` | Resolve one model query (e.g. 'Core:Notes' or 'VCO-1') and return its metadata. |
| `rack_list_modules` | `query? subpatchId:num? deep:bool?` | List modules in the patch, optionally filtered by query, subpatch and deep subtree. |
| `rack_get_module` | `moduleId:num` | Return one module with its full parameter and port details. |
| `rack_add_module` | `model? plugin? slug? x:num? y:num? nodalX:num? nodalY:num? subpatchId:num?` | Create a module from a model query (plugin:slug or model name) or explicit plugin+slug, optionally positioned and placed in a subpatch. |
| `rack_remove_module` | `moduleId:num` | Remove a module and disconnect its cables (undoable). |
| `rack_get_param` | `moduleId:num param:name|idx` | Get a module parameter by name, label or integer index. |
| `rack_set_param` | `moduleId:num param:name|idx value:num? scaled:num?` | Set a module parameter by name/label/index. Provide either raw value or scaled 0..1 value. |
| `rack_list_params` | `moduleId:num` | List all parameters of a module. |
| `rack_set_module_bypass` | `moduleId:num bypassed:bool` | Bypass or unbypass a module. |
| `rack_move_module` | `moduleId:num x:num? y:num? nodalX:num? nodalY:num?` | Move a module in the Eurorack view (x,y) and/or Nodal view (nodalX,nodalY). |

### Monadic modules

Monadic groups link same-model instances in the patch with an explicit shared
parameter mask and optional synchronized outputs; see
[`../monadic_modules.md`](../monadic_modules.md). Module JSON returned by
`rack_get_module`/`rack_get_patch` includes `monad`; parameter JSON includes
`monadShared`. Successful monad link/mask/sync mutations push an undoable
`MonadChange` history action (restores membership, mask, sync flag and shared
parameter values).

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_monad_list` | `model?:string` | List monad groups (`id`, `name`, `plugin`, `slug`, `model`, `fullName`, `memberCount`, `leaderId`, `memberIds`, `sharedParams`, `syncOutputs`), optionally filtered by model/plugin/slug/name. Read-only. |
| `rack_monad_get` | `moduleId:num` | Return a module's monad link info (`linked`, and when linked `id`, `name`, `memberCount`, `leaderId`, `memberIds`, `sharedParams`, `syncOutputs`). Read-only. |
| `rack_monad_create` | `moduleId:num sharedParams?:int[]` | Create a monad group for a module (empty shared mask by default; optional list of parameter indices to share). |
| `rack_monad_create_from_selection` | `moduleIds?:int[]` | Create a monad from the current rack selection (or optional module ids); all modules must share one model, and linked selected modules are moved into the new group as one undoable history action. |
| `rack_monad_join` | `moduleId:num monadId:string` | Join a same-model existing group; only the group's shared parameters are snapshotted from the leader. |
| `rack_monad_rename` | `moduleId:num name:string` | Rename the module's monad group. Names persist on every member; an empty name resets to the generated readable name (`Branches A`, ...). |
| `rack_monad_unlink` | `moduleId:num` | Unlink a module from its group (values kept; group removed when empty). |
| `rack_monad_set_shared_params` | `moduleId:num sharedParams:int[]` | Replace the group's shared-parameter mask atomically (newly shared parameters snapshot the leader value; removed ones keep values and stop propagating). An unlinked module is auto-created unless the list is empty. |
| `rack_monad_set_param_shared` | `moduleId:num param:string|int shared:bool` | Enable/disable sharing one parameter by name, label or index. `shared:true` on an unlinked module creates a monad; `shared:false` on an unlinked module errors. |
| `rack_monad_set_sync_outputs` | `moduleId:num enabled:bool` | Enable/disable synchronized output mirroring (leader output voltages copied to followers before cable transfer). |

### Cables and ports

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_list_cables` | *(none)* | List all complete cables with endpoints and color. |
| `rack_connect` | `outputModuleId:num outputPort:name|idx inputModuleId:num inputPort:name|idx color? replace:bool?` | Connect an output port to an input port. Ports can be names/labels or integer indices. By default replaces cables on the input. |
| `rack_disconnect_cable` | `cableId:num` | Remove a cable by cable id. |
| `rack_disconnect_port` | `moduleId:num port:name|idx isInput:bool?` | Disconnect all cables from one module port. |

### Subpatches

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_list_subpatches` | *(none)* | List all groups/subpatches with counts, collapsed state, panel metadata and errors. |
| `rack_get_subpatch` | `subpatchId:num` | Return one subpatch by id. |
| `rack_group_modules` | `moduleIds:ids[] name? parentId:num?` | Group module ids into a new subpatch/group. |
| `rack_ungroup_subpatch` | `subpatchId:num` | Ungroup a subpatch, returning its modules to its parent. |
| `rack_update_subpatch` | `subpatchId:num name? color? collapsed:bool?` | Rename, recolor or collapse/expand a subpatch. |
| `rack_move_modules_to_subpatch` | `moduleIds:ids[] subpatchId:num` | Move module ids into a subpatch (0 for root). |

### Virtual ports

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_list_virtual_ports` | `subpatchId:num?` | List virtual boundary ports, optionally for one subpatch. |
| `rack_add_virtual_port` | `subpatchId:num moduleId:num port:name|idx isInput:bool? name?` | Expose a module port as a virtual port on a subpatch. |
| `rack_remove_virtual_port` | `virtualPortId:num` | Remove a virtual port and its targets. |
| `rack_rename_virtual_port` | `virtualPortId:num name` | Rename a virtual port. |
| `rack_add_virtual_port_target` | `virtualPortId:num moduleId:num port:name|idx` | Add a target module port to a virtual port. |
| `rack_remove_virtual_port_target` | `virtualPortId:num moduleId:num port:name|idx` | Remove a target module port from a virtual port. |

### Custom panels

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_set_panel` | `subpatchId:num script? source? name? hp:num?` | Attach an AngelScript custom panel to a group by repository script name or inline source. The script must set p.hp. |
| `rack_get_panel` | `subpatchId:num` | Return a group's custom panel metadata, source, values, build error, `activeView`, `views` and `viewCount`. |
| `rack_clear_panel` | `subpatchId:num` | Remove the custom panel from a group. |
| `rack_set_panel_value` | `subpatchId:num name value:num` | Set a panel macro/component value (0..1) by name. |
| `rack_get_panel_value` | `subpatchId:num name` | Get a panel macro/component value by name. |
| `rack_set_panel_hp` | `subpatchId:num hp:num` | Set a group panel width in HP (the panel script also sets p.hp). |
| `rack_reload_panels` | *(none)* | Rebuild all custom panel and root presentation instances. |

### Root presentation

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_get_presentation` | *(none)* | Return the root patch presentation panel metadata, source, values, optional `design` model string, `openOnLoad` flag, build state, error, `activeView`, `views` and `viewCount` (`has`, `built`, `active`, `openOnLoad`, `name`, `width`, `height`, `activeView`, `views`, `viewCount`). |
| `rack_set_presentation` | `script? source? name?` | Attach or update the full-surface root patch presentation interface from a repository script name or inline source. The script defines `buildPanel(Panel@ p)` and can use `p.width`/`p.height`; `p.hp` is not required. |
| `rack_clear_presentation` | *(none)* | Remove the root patch presentation interface and exit presentation mode. |
| `rack_set_presentation_value` | `name value:num` | Set a root presentation panel macro/component value (0..1) by name. |
| `rack_get_presentation_value` | `name` | Get a root presentation panel macro/component value by name. |
| `rack_set_presentation_active` | `active:bool` | Show or hide presentation mode for the current root patch (same as F5). |
| `rack_set_presentation_open_on_load` | `openOnLoad:bool` | Set the saved `openOnLoad` checkbox flag on the root presentation (undoable); when true, loading the patch enters presentation mode automatically. |
### Panel designer (WYSIWYG)

All tools accept `target` (`"presentation"` default, or `"panel"` with
`subpatchId`). Mutating tools validate and regenerate `panelSource` from the
design model, store it in the patch (undoable) and reload the panel; results
return the compact design without `source` (use `rack_get_panel_design` for
source/build state). See [`panel-designer.md`](panel-designer.md).

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_get_panel_design` | `target? subpatchId?` | Read design model, source, `synced`, `built`, `designerActive`, `activeView`, `error`. |
| `rack_set_panel_design` | `design:object\|string name?` | Replace the full design JSON model (validates/generates script/undoable). |
| `rack_create_panel_design` | `name?` | Create a new empty editable design for the target. |
| `rack_design_add_component` | `kind view? name? label? x? y? w? h? radius? fontSize? value? color? background? macro? viewTarget? horizontal? visible? enabled?` + audio `source? moduleId? portId? channelMode? fftSize? scale? smoothing? displayMode? trigger? cycles? colorMode? orientation? tilt? historyColumns? calDb? overlay? peakHistory? waveformLoop? waveformSpeed?` | Add a component to the active design view (kinds: knob, slider, button, toggle, label, led, meter, display, custom, image, filmstrip, oscilloscope, waveform, spectrum, spectrogram, loudness, vu, stereometer). Audio kinds auto-create/reuse an `audioSources[]` tap from `source` + `moduleId`/`portId`/`channelMode`. |
| `rack_design_update_component` | `name newName?` + component fields + audio options | Update/rename a component (values, geometry, colors, macro, viewTarget, flags, audio analysis options/source). |
| `rack_design_remove_component` | `name` | Remove a component. |
| `rack_design_add_macro` | `name? value?` | Add a panel macro (0..1). |
| `rack_design_update_macro` | `name newName? value?` | Update/rename a macro (updates component references). |
| `rack_design_remove_macro` | `name` | Remove a macro and clear component references. |
| `rack_design_add_binding` | `owner? (component\|macro) name module? moduleId? param? min? max?` | Add a parameter binding (empty module = `bindParam`, `module` = `bind`, `moduleId` = `bindId`). |
| `rack_design_update_binding` | `owner? name index module? moduleId? param? min? max?` | Update binding at index. |
| `rack_design_remove_binding` | `owner? name index` | Remove binding at index. |
| `rack_design_add_view` | `name?` | Add a named view/page (max 16). |
| `rack_design_rename_view` | `name newName` | Rename view and update `viewTarget` references. |
| `rack_design_remove_view` | `name` | Remove a view and its components (≥1 view remains). |
| `rack_design_update` | `title? background? accent? hp? canvasWidth? canvasHeight?` | Update panel metadata/canvas size (canvas for presentation, HP for groups). |
| `rack_design_add_asset` | `id? name? format? width height data` | Embed a base64 image asset (PNG/JPEG/BMP/GIF) in the design assets table. |
| `rack_design_remove_asset` | `id` | Remove an unused image asset. |
| `rack_design_move_layer` | `name view? index?` | Reorder a layer/component within a view or move it to another view at an index. |
| `rack_design_move_component` | `name view` | Move a component to another view. |
| `rack_design_duplicate_component` | `name newName? view? x? y?` | Duplicate a component with a unique name. |
| `rack_design_duplicate_view` | `name newName?` | Duplicate a view and its components. |
| `rack_design_move_view` | `name index` | Reorder a view in the list. |
| `rack_design_add_audio_source` | `target? subpatchId? name? label? moduleId? portId? portName? channelMode?` | Add a named entry to `audioSources[]` (max 16) for audio monitor components. |
| `rack_design_update_audio_source` | `name newName? label? moduleId? portId? portName? channelMode?` | Update/rename an `audioSources[]` entry (renaming updates component `source` references). |
| `rack_design_remove_audio_source` | `name` | Remove an `audioSources[]` entry. |
| `rack_set_panel_view` | `target? subpatchId? name` | Switch the active view/page of the presentation or group panel. |
| `rack_open_panel_designer` | `target? subpatchId?` | Open the WYSIWYG Panel Designer overlay for the target. Script-authored panels without a design open in the script editor (`scriptEditor:true`). |
| `rack_close_panel_designer` | *(none)* | Close the Panel Designer overlay. |

### Tools, scripts and scripting API

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_list_tools` | *(none)* | List the tool catalog: My Tools, examples, metadata, recent names and attached scripts (without source). |
| `rack_list_scripts` | *(none)* | List user tools, examples, and patch-attached scripts with metadata, favorites, recent state and patch status. |
| `rack_read_script` | `name builtin:bool?` | Read a user tool or bundled example. |
| `rack_write_script` | `name source` | Create or overwrite a user tool in My Tools. |
| `rack_write_new_tool` | `source name?` | Create a new user tool with a unique name derived from `name` (never overwrites); returns the created name. |
| `rack_delete_script` | `name` | Delete a user tool. |
| `rack_rename_script` | `oldName newName` | Rename a user tool. |
| `rack_copy_example_script` | `name` | Copy a bundled example into My Tools under a unique non-overwriting name. |
| `rack_duplicate_tool` | `name builtin:bool?` | Duplicate a user tool or example under a unique user name; returns the created name. |
| `rack_import_tool` | `path` | Import an external `.as` file as a new unique user tool; returns the created name. |
| `rack_set_tool_metadata` | `name description? tags? favorite?` | Partially update tool metadata (`.script-meta.json`); omitted fields are preserved. |
| `rack_run_tool` | `name builtin:bool? privileged:bool? timeoutMs:num?` | Run a saved tool or bundled example once against the live document (not attached). Records recent usage; returns `{ok, output, error, name, builtin, ms}`. |
| `rack_use_tool` | `name builtin:bool? autorun:bool?` | Activate a tool in the current patch: duplicate examples into My Tools, attach, enable/run once, record recent usage. |
| `rack_list_attached_scripts` | *(none)* | List scripts attached to the current patch with runtime, error and sync state. |
| `rack_attach_script` | `name autorun:bool? builtin:bool?` | Attach a tool or example to the current patch (disabled until enabled). |
| `rack_detach_script` | `name` | Detach a script from the current patch. |
| `rack_update_attached_script` | `name enabled?:bool autorun?:bool` | Enable/disable or toggle autorun on an attached script. Enabling validates and runs the script once (stays disabled on error). |
| `rack_sync_attached_script` | `name` | Refresh an attached patch script source from its user tool file on disk. |
| `rack_save_attached_as_tool` | `name newName?` | Save an attached patch script source as a new unique user tool and rename the attachment. |
| `rack_list_script_api` | `query? category? limit:num?` | Return the AngelScript API manifest (types, methods, functions) with optional filter. |
| `rack_editor_state` | *(none)* | Return the active Script Panel editor buffer (text, cursor, selection, diagnostics, tabs, dirty/debug state, debug line and breakpoints). |
| `rack_editor_diagnostics` | *(none)* | Return the last diagnostics shown by the Script Panel editor for the active buffer. |
| `rack_editor_check` | `source? filename? mode?` | Compile the active buffer (or provided source) without executing it and return structured diagnostics (`script` or `panel` mode). |
| `rack_editor_open` | `name` | Open a user script or bundled example in a Script Panel editor tab. |
| `rack_editor_apply_edit` | `source? start? length? text?` | Replace the active editor buffer text, or replace a `[start, length)` byte range with `text`. The edit is undoable. |
| `rack_editor_save` | `name?` | Save the active editor buffer to the script library (optional `name`), or apply it when editing a panel/presentation source. |
| `rack_editor_debug` | `action source? filename? breakpoints?:int[] privileged?` | Control the AngelScript debugger: `start`, `continue`, `stepOver`, `stepInto`, `stepOut`, `stop`, or `state`. Start defaults to the active editor buffer (not panel scripts); returns paused line, stack, variables and output. |
| `rack_run_script` | `source filename? mode? privileged:bool? timeoutMs:num?` | Run AngelScript against the live document. Modes: console (snippet or main/onLoad) or script (script file main/onLoad). Runs on the UI thread with timeout and rollback on error. |

### Audio analysis

Direct wrappers for the `rack.audio` analysis engine (see
[`audio-analysis.md`](audio-analysis.md)); scripts and panels can share the
same named sources.

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_list_audio_sources` | *(none)* | List active audio taps (`name`, `moduleId`, `portId`, `channelMode`, `active`, `resolved`, `droppedSamples`, `discontinuity`). |
| `rack_audio_source` | `action:create|configure|release|reset name moduleId? portId? channelMode? waveformSamples? levels? loudness? spectrumFftSize? spectrumSmoothing? spectrogramFftSize? spectrogramColumns? spectrogramRows? spectrogramSmoothing? stereo?` | Create/configure/release audio sources or reset integrated loudness. `create` requires `moduleId`+`portId` (`channelMode` default `mono`); analysis options can be applied during create or with `configure`. |
| `rack_audio_snapshot` | `name includeWaveform? includeSpectrum? includeSpectrogram? includeStereo? maxPoints?` | Return the latest snapshot: validity/age/scope, levels, loudness, waveform/spectrum/spectrogram/stereo summaries; `include*` adds downsampled arrays capped by `maxPoints` (default 2048, max 131072). |

### Patch persistence and history

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_save_patch` | `path?` | Save the current patch to its path or the given path. |
| `rack_load_patch` | `path` | Load a patch file from disk (destructive: replaces the current patch). |
| `rack_undo` | *(none)* | Undo the last document action. |
| `rack_redo` | *(none)* | Redo the last undone document action. |


### Tool behavior notes

- `rack_get_patch` returns `info`, `view`, `modules`, `cables`, `subpatches`,
  `virtualPorts`, `attachedScripts`, `presentation` and `audioSources`.
  Subpatch and presentation entries include `views`/`activeView` (group
  subpatches expose `panelViews`/`panelActiveView`), and attached scripts
  include runtime/sync state.
- `rack_list_models` queries support words plus `plugin:`, `tag:`, `slug:`,
  `name:` filters. `rack_resolve_model` resolves one query; use
  `plugin:slug` (e.g. `Core:Notes`) for exact matches.
- `rack_add_module` accepts `model` (query) or explicit `plugin`+`slug`, plus
  optional `x`,`y`,`nodalX`,`nodalY`,`subpatchId`.
- `rack_set_param` needs either `value` (raw parameter value) or `scaled`
  (`0..1`). `rack_connect` replaces existing cables on the input by default;
  pass `replace:false` to add a second cable.
- Custom panels: `rack_set_panel` takes `script` (repository/example name) or
  `source` (inline AngelScript), optional `name` and `hp`. The script itself
  must set `p.hp` in `buildPanel(Panel@ p)`. Builds happen on the next UI
  step; check `rack_get_panel` (`built`, `hp`, `activeView`, `error`) afterwards.
  Script-drawn panels/presentations use the default rendering recipe
  (`docs/agent/performance.md`): cache static artwork in `CanvasImage`, batch
  repeated geometry in reusable `Path`s, use `textSpaced`, keep dynamic/theme
  chrome live, and measure `Panel.drawMs` / `CanvasImage.renderCount` /
  `blitCount` after edits.
- Root presentation: `rack_set_presentation` uses the same `buildPanel` but no
  `p.hp`; `p.isPresentation` is true and `p.width`/`p.height` are the live
  presentation surface size (window size, or the reduced top area when split
  view with the Script panel is active). It rebuilds on window or split-view
  resize; check `rack_get_presentation` (`has`, `built`, `active`, `width`,
  `height`, `activeView`, `openOnLoad`, `error`). Use
  `rack_set_presentation_open_on_load` to save the auto-open flag; it is
  persisted in the patch file and takes effect on the next load.
- Panel designer: `rack_get_panel_design` reports `hasDesign`, `design`,
  `source`, `synced`, `built`, `designerActive`, `error`. `rack_set_panel_design`
  accepts an object or JSON string; the `rack_design_*` tools apply one
  validated operation at a time (they auto-create a default design on the
  document `design.op` path, but calling `rack_create_panel_design` first is
  clearest for MCP workflows). Components have unique names across views;
  `macro` links to a macro, `viewTarget` switches views on click. Presentation
  designs scale the `canvasWidth`×`canvasHeight` layout to the live surface;
  group designs use `hp` width. Existing script-authored panels are not
  modified until `rack_set_panel_design`/`rack_create_panel_design` is called.
  Audio monitor components use named `audioSources[]` taps (`source` field);
  `moduleId`/`portId`/`channelMode` on `rack_design_add_component` create or
  update that tap. Group panels may tap any output port of the patch.
- Audio analysis: use `rack_list_audio_sources`, `rack_audio_source` and
  `rack_audio_snapshot` directly, or use `rack.audio.source(...)` /
  `AudioSnapshot@ s = src.snapshot()` inside `rack_run_script` and panel
  scripts; see [`audio-analysis.md`](audio-analysis.md).
- Tools: user Tools live in `<Rack user dir>/tools` (legacy `scripts` folder
  migrated automatically), examples in `res/tools/examples`, metadata in
  `.script-meta.json`. `rack_list_tools` returns `{tools, examples, metadata,
  recent, attached}` (attached entries omit `source`); use `rack_run_tool` to
  run a tool once (unprivileged by default; `privileged:true` allows file/patch
  writes), `rack_use_tool` to duplicate examples and attach/enable in the patch,
  `rack_set_tool_metadata` for description/tags/favorite, and
  `rack_sync_attached_script` / `rack_save_attached_as_tool` to reconcile patch
  copies with files. Notes: `rack_attach_script` attaches disabled;
  `rack_update_attached_script` enables/disables and toggles `autorun`
  (enabling runs once and stays disabled on error).
- Debugger: `rack_editor_debug` drives the interactive debugger on the
  active editor buffer or an inline source; `rack_editor_state` reports
  `debugActive`, `debugLine` and `breakpoints`.
- `rack_run_script`: `source` is AngelScript; `mode:"console"` runs bare
  statements or `main()`/`onLoad()`, `mode:"script"` compiles a script file
  and runs `main()`/`onLoad()`. `privileged:false` (default) blocks
  `rack.savePatch` and script-file writes; `timeoutMs` is clamped to
  `50..10000` (default `1500`). Returns `{ok, output, error}`.
- UI navigation/screenshots: `rack_navigate` switches between all interfaces
  (canonical ids above) or cycles with `next`/`prev`; optional `tab` (Scripting
  `console`/`editor`; `tools`/`patch`/`this-patch` open the Tools manager), `view` (presentation page), `page` (Settings:
  `appearance`, `interface`, `navigation`, `engine`, `modules`, `library`, plus aliases
  `nav`, `camera`, `audio`, `audio-engine`, `libraries`, `providers`, `provider`, `plugins`,
  `updates`) and `subpatchId`/`designerTarget` (Panel Designer) refine the target;
  `interface`, `name` and `target` are accepted interface keys. Navigating to
  `designer` on a script-authored panel falls back to the Script editor and
  reports `fallback:true` with the actual `interface`.
  `rack_screenshot` renders the live `Scene` into a private offscreen
  framebuffer with Rack's NanoVG context, encodes PNG at the window
  framebuffer size (max 24 megapixels) and never captures the OS desktop;
  warm captures take about 0.5 s. Script equivalents:
  `rack.get_interface()`/`rack.currentInterface`, `rack.interfaces()`,
  `rack.navigate(target, tab="", view="", page=-1, subpatchId=0, designerTarget="")`,
  `rack.setInterface(target)`, `rack.nextInterface()`/`rack.prevInterface()`,
  `rack.screenshot([path])`. Navigation and screenshots are refused inside
  panel callbacks; `rack.screenshot(path)` requires a privileged script run.
- Thumbnails: `rack_get_patch_thumbnail` returns the current patch render
  (`source:"rendered"`) or reads a `.vcv` archive entry (`source:"file"`)
  without loading the patch; `rack_get_selection_thumbnail` renders the
  current selection (`source:"rendered"`), reads a `.vcvs` file
  (`source:"file"`), or reads clipboard selection JSON
  (`source:"clipboard"`). PNG bounds are `512×384` max and `512 KiB`; legacy
  `.vcv` root `screenshot.png` is accepted with relaxed bounded limits
  (`2 MiB`, `2048×2048`, `4 MiPx`). Errors are clear when no GL window is
  available, the selection/patch is empty or the archive entry is
  missing/invalid. Thumbnails can also be captured in AngelScript with
  `rack.patchThumbnail([path])` and
  `rack.selectionThumbnail([source[, path]])` (refused inside panel
  callbacks; path/file/clipboard modes require a privileged run).
- Monadic modules: `rack_monad_set_param_shared` and `rack_monad_create` with
  `sharedParams` snapshot the leader value for newly shared parameters;
  unsharing leaves values untouched and stops propagation. Group names are
  readable, persisted on every member and edited with `rack_monad_rename`
  (empty resets to a generated free name). Invalid modules,
  parameter indices, stale group ids or model mismatches return errors without
  mutating state. Module removal undo/redo and monad link/mask/sync/rename tool
  calls are recorded as undo history actions (`MonadChange` snapshots affected
  module JSON including names).
- `rack_load_patch` and `rack_clear_panel`/`rack_remove_module`/script
  deletes are destructive; mutation tools (including monad operations) are
  undoable with `rack_undo` except loading a different patch (which resets
  history).
- `rack_attach_script` attaches a tool or example disabled until enabled;
  `rack_run_script` and `rack_run_tool` do not need attachment.
- Views: `rack_get_panel`, `rack_get_presentation` and `rack_get_subpatch`
  report active view and available view names; switch pages with
  `rack_set_panel_view({target, subpatchId?, name})` and edit view pages with
  the `rack_design_*_view` tools or script `Panel.renameView/removeView/
  moveView/duplicateView` / `Rack.designOp`.

## Resources

| URI | MIME | Content |
| --- | --- | --- |
| `rack://patch` | `application/json` | Complete current document snapshot (same as `rack_get_patch`) |
| `rack://api` | `application/json` | Full AngelScript API manifest (713 entries) |
| `rack://scripts` | `application/json` | User tools, examples and patch-attached scripts |
| `rack://tools` | `application/json` | Tool catalog with metadata, recent usage and attached state |
| `rack://guide` | `text/markdown` | Workflow and safety guide for agents |
| `rack://status` | `application/json` | Running state, endpoint, pid, discovery path, counts |
| `rack://script/{name}` | `text/plain` | Source of a user script or bundled example |

## Prompts

- `rack_build_patch` — argument `goal` (required). Builds a prompt describing
  the current patch and instructing the agent to inspect, plan, use the live
  tools, and verify results.
- `rack_debug_patch` — argument `problem` (required). Inspects the patch and
  proposes/applies minimal fixes.

## Example session (direct TCP)

```python
import json, socket
disc = json.load(open("/Users/me/Library/Application Support/Rack2/mcp.json"))
s = socket.create_connection(("127.0.0.1", disc["port"]), timeout=5)
f = s.makefile("rwb", buffering=0)
f.write((json.dumps({"rackAuth": disc["token"]}) + "\n").encode())
assert f.readline().decode().strip() == '{"rackAuth":"ok"}'

def rpc(method, params=None, id=1):
    req = {"jsonrpc": "2.0", "id": id, "method": method}
    if params is not None:
        req["params"] = params
    f.write((json.dumps(req) + "\n").encode())
    return json.loads(f.readline())

print(rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                         "clientInfo": {"name": "demo", "version": "1"}}))
tools = rpc("tools/list", id=2)["result"]["tools"]
patch = json.loads(rpc("tools/call", {"name": "rack_get_patch", "arguments": {}}, id=3)
                   ["result"]["content"][0]["text"])
```

With the bridge, the same session is just newline-delimited MCP JSON on
stdin/stdout (no auth line; the bridge authenticates). A reproducible smoke
test covers direct TCP and bridge flows: `python3 adapters/mcp/smoke_test.py`
(requires a running Rack instance and `./rack-mcp`).

## Agent workflow guidance

1. `rack_get_patch` first; list modules/params/ports before editing.
2. Resolve modules with `rack_list_models`/`rack_resolve_model`; prefer
   `plugin:slug` exact queries when scripting.
3. Make small, verifiable steps (`rack_add_module` → `rack_connect` →
   `rack_set_param`) and inspect with `rack_get_module`/`rack_get_patch`.
4. Group related modules with `rack_group_modules`, expose ports with
   virtual-port tools, and attach custom panels with `rack_set_panel`.
5. For batch/procedural edits use `rack_run_script`; consult
   [`scripting-api.md`](scripting-api.md) or `rack://api` for the full API.
6. Use `rack_undo`/`rack_redo` on mistakes; verify panel builds with
   `rack_get_panel` and script output in the tool result. For script-drawn
   panels and presentations, apply the default rendering recipe
   ([`custom-panels.md`](custom-panels.md#default-rendering-recipe-performance-by-default),
   [`performance.md`](performance.md)): guarded `CanvasImage` backdrop and
   component sprites, reusable `Path` batches, `textSpaced`, and direct
   fallbacks; verify `Panel.drawMs`, static `renderCount == 1` and rising
   `blitCount` before reporting done.
7. Presentation mode: `rack_set_presentation` (example `presentation.as` or
   inline source) → `rack_get_presentation` (`built:true`) →
   `rack_set_presentation_value` → `rack_set_presentation_active(true)`.
   See [`presentation.md`](presentation.md).
8. WYSIWYG panel designer: `rack_create_panel_design` →
   `rack_design_add_component`/`_macro`/`_binding`/`_view` →
   `rack_get_panel_design` (`built:true`, `synced:true`) →
   `rack_set_panel_view` → `rack_set_presentation_active(true)` or
   `rack_open_panel_designer`; use `target:"panel", subpatchId` for group
   panels. See [`panel-designer.md`](panel-designer.md).
9. Tools: `rack_list_tools` → `rack_write_new_tool` / `rack_read_script` /
   `rack_set_tool_metadata` → `rack_run_tool` or `rack_use_tool`; see the
   `rack-tools` skill and resource `rack://tools`.
10. Monadic groups and thumbnails: inspect `rack_monad_list`/`rack_monad_get`,
    create/join/unlink or toggle the shared mask with `rack_monad_*`, and
    retrieve visual previews with `rack_get_patch_thumbnail` /
    `rack_get_selection_thumbnail`; see
    [`../monadic_modules.md`](../monadic_modules.md) and
    [`thumbnails.md`](thumbnails.md).

## Security model

- The server binds **loopback only** (`127.0.0.1`) and requires a random
  128-bit per-process token from the first line of each connection. The auth
  line is capped at 4 KB and must arrive within 5 s; request lines are capped
  at 32 MB, batches at 64 requests, and editor buffers at 1 MB.
- The token is stored in the user-dir `mcp.json` written from a unique
  `0600` temporary file and atomically renamed into place; keep it private.
  Rotate by restarting Rack (`:mcp restart`) — a new token is generated per
  server start.
- No network exposure, no shell execution, no filesystem access beyond the
  Rack script library and user-scoped patch save/load paths explicitly invoked
  by tools. Script runs are sandboxed in AngelScript (memory/stack/time/API
  call limits, no host process access) and unprivileged by default.
- `rack_load_patch` can read a patch file path requested by the client; only
  expose the server to trusted local agents.
- `rack_screenshot` captures only Rack's own OpenGL scene (no OS desktop or
  other windows), caps output at 24 megapixels, and writes a PNG only to the
  explicitly requested `path`. Script-side path saving is restricted to
  privileged runs; unprivileged runs receive base64 data only.
- Thumbnail tools never capture the OS desktop and never expose arbitrary
  files: patch/selection archive reads are bounded (`512 KiB` PNG; `16 MiB`
  selection JSON) and require explicit `path` or `clipboard` calls; current
  content rendering is refused inside panel callbacks. Script-equivalent
  `Rack.patchThumbnail`/`Rack.selectionThumbnail` require a privileged run for
  `path`, `file` and `clipboard` modes.

## Troubleshooting

| Symptom | Cause / fix |
| --- | --- |
| `rack-mcp: no Rack MCP discovery file` | Rack not running, MCP disabled, or wrong user dir. Start Rack, check Settings → Modules, or pass `--discovery` / `RACK_USER_DIR`. |
| Bridge times out waiting for Rack | Rack is showing a modal dialog (e.g. safe-mode missing-module alert) and not stepping the UI thread; dismiss it or relaunch with a clean settings file. Increase `RACK_MCP_WAIT_MS`. |
| `rackAuth: denied` | Stale `mcp.json` from another process or token mismatch; restart Rack (`:mcp restart`) and retry. |
| Port already in use | Default auto-increments; if a fixed port fails check `rack://status` or `:mcp` and `lastError`. |
| Tool errors about transaction | Script mutations only run between frames; retry after the current edit completes, or let the previous call finish. |
| Panel `built: false` | Read `error` from `rack_get_panel`: usually missing `p.hp = N` (1..128), syntax error, or runtime error during `buildPanel`. Fix source and call `rack_reload_panels`. |
| Script `ok: false` | Inspect `error`/`output`; attached scripts and `rack_run_script` are unprivileged by default (`rack.savePatch`/`scripts.write` require `privileged:true` or explicit tools). |
| Stale discovery after crash | Delete `mcp.json` or restart Rack; the bridge checks the live endpoint and reports failure after `RACK_MCP_WAIT_MS`. |

## Testing checklist

- `rack-mcp --help` / `--version`.
- Start Rack with `RACK_USER_DIR=<tmp>` and verify `mcp.json` permissions
  `-rw-------`.
- Direct TCP: auth, `initialize`, `tools/list` (130), `resources/read`
  `rack://api` (713), `rack_run_script`, panel build, `rack_undo`/`rack_redo`,
  presentation get/set/value/active, panel/group views and Tools metadata/run/attach helpers, panel designer get/create/component/
  macro/binding/view/switch/open/close, interface get/list/navigate and
  screenshot (PNG image content, Rack window only).
- Bridge: `initialize`, `tools/list`, `tools/call rack_get_patch`,
  `resources/read rack://guide`, clean exit on stdin EOF.
- UI: Settings toggle and `:mcp` console output; server stops/restarts and
  discovery is removed on clean shutdown.
