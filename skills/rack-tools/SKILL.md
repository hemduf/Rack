---
name: rack-tools
description: "Create, organize, run and manage VCV Rack 2.6.6 user Tools and bundled examples: the Tools menu/manager (Ctrl/Cmd+Shift+T), View → Command Palette… command launcher (Ctrl/Cmd+Shift+P), My Tools/Examples/In This Patch sections, favorites/recent metadata, import/export/duplicate, patch activation and sync, AngelScript Scripts/ScriptInfo API, MCP tool catalog tools and reference examples. Use when the user asks to create or edit a Tool, organize My Tools, manage favorites/metadata, attach/use a Tool in a patch or presentation, inspect attached scripts, or understand where Tools are stored and how they differ from Scripting console/editor."
---

# Rack Tools

**Tools** are top-level user extensions stored as AngelScript `.as` files in
the user Rack folder. A Tool can be a one-shot command (`main`/`onLoad`), an
event script (`onTick` once attached to a patch), a group custom panel
(`buildPanel` with `p.hp`), or a root presentation panel (`buildPanel` with
`p.width`/`p.height`).

Tools are managed outside the Scripting panel:
- **Tools menu** in the menu bar (Tools, Favorites, Recent, New/Import tool,
  Open Tools Folder).
- **Tools manager** (`Ctrl/Cmd+Shift+T` or `:tools`): sections **My Tools**,
  **Examples**, **In This Patch**; detail pane with description, tags,
  favorite, import/export/duplicate/rename/delete/reveal, Run, Use in patch,
  Test, Sync patch copy, and interface entries for current panels/presentation.
- **Command Palette** (**View → Command Palette…**, `Ctrl/Cmd+Shift+P`):
  fuzzy-search Tools and commands; `Enter` runs, `Ctrl/Cmd+Enter` uses in
  patch, `Alt/Shift+Enter` opens the editor, results show inline. Every menu
  bar command (File, Edit including selection actions, View, Tools, Engine,
  Help including dynamic submenus such as recent files, favorites, cable
  colors, languages and sample rates) is collected from the same
  `MenuSink`/`Command` definitions as the menus, so there is no duplicate
  command list. Checkable entries show their state (`✓`), unavailable entries
  are shown as Unavailable and cannot run.
- **Scripting** remains Console + Editor (tabs `console`/`editor`); the old
  Library/API tabs and the `res/scripts` user folder were replaced.

## Storage and formats

- User tools: **`<Rack user dir>/tools`** (for example
  `~/Library/Application Support/Rack2/tools` on macOS); filenames end in
  `.as`, names are 1..124 chars, unique, no path separators/symlinks.
- Legacy `scripts` folder migration is automatic on first access; files and
  `.script-meta.json` entries move into `tools`.
- Metadata: `<Rack>/tools/.script-meta.json` maps tool names to
  `{description, tags, favorite}` as JSON. Missing descriptions fall back to
  the first `//` comment line of the source.
- Recent usage: `<Rack>/tools-prefs.json` (`recent` array, newest first).
- Bundled examples: **`res/tools/examples`** (installed under
  `<App>/Contents/Resources/res/tools/examples`); legacy fallback
  `res/scripts/examples` is read-only compatibility.
- Patch copies live in the patch JSON (`scripts[]` attachments with source
  snapshot; UI shows `sourceDiffers` when the file changed after attaching).
  Presentations/panels are stored in the patch itself.

## Tool contract and examples

- One-shot command: define `void main()` or `void onLoad()`.
- Attached tick script: define `void onTick()`; attach then enable/autorun.
- Group panel: `void buildPanel(Panel@ p) { p.hp = N; ... }`.
- Presentation: `void buildPanel(Panel@ p) { ... p.width/p.height ... }` and
  attach with `rack.setPresentation("name.as")` or MCP `rack_set_presentation`.
- Reference examples in `res/tools/examples/`:
  - `hello.as` — model search/printing.
  - `inspect_patch.as` — list modules and parameters.
  - `build_voice.as` — create Core modules and place them in the Nodal view.
  - `on_tick.as` — attached `onTick` event script.
  - `custom_panel.as` — group panel with macros, bindings, Canvas, cache, Path.
  - `presentation.as` — full-surface presentation with responsive layout.
  - `views_demo.as` — multi-view panel with `addView`/`duplicateView`/`moveView`
    and `viewTarget` navigation.
  - `tools_catalog.as` — read-only Scripts/Tools API catalog demo.
  - `audio_monitor.as` — `rack.audio` snapshot and monitor example.

## AngelScript API (`scripts`, `ScriptInfo`)

Complete manifest: `docs/agent/scripting-api.md` and `rack://api`
(683 entries across 23 categories). Always verify exact signatures there.
`Scripts` (`scripts.`) entries:

| Method | Behavior |
| --- | --- |
| `ScriptInfo[]@ list()` | User tools with `description`, `tags`, `favorite`, `inPatch`, `patchEnabled`, `patchAutorun`, `sourceDiffers`, `hasOnTick`, `hasBuildPanel`. |
| `ScriptInfo[]@ examples()` | Bundled example tools with metadata/description and capabilities. |
| `ScriptInfo[]@ favorites()` | Favorite user tools. |
| `string[]@ recent()` | Recently run/used tool names, newest first. |
| `string read(name)` / `string readExample(name)` | Read user/example source. |
| `void write(name, source)` | Create/overwrite a user tool (privileged). |
| `void remove(name)` / `void rename(oldName, newName)` | Delete/rename (privileged; metadata follows renames). |
| `void copyExample(name)` | Copy an example under a unique name (privileged). |
| `string duplicate(name, builtin = false)` | Duplicate a user tool or example under a unique user name; returns created name. |
| `string writeNew(name, source)` | Write a new uniquely named user tool; returns created name. |
| `string importTool(path)` | Import an external `.as` file under a unique name (privileged). |
| `string metadataJson()` | Return the `.script-meta.json` metadata map as JSON. |
| `void setMetadata(name, description, tags, favorite)` | Replace all metadata fields (privileged). |
| `void setFavorite(name, favorite)` | Toggle favorite while preserving description/tags (privileged). |
| `ScriptInfo[]@ attached()` | Patch-attached scripts with runtime/error/sync state. |
| `void attach(name, autorun = false, builtin = false)` | Attach a tool/example disabled (privileged). |
| `void detach(name)` | Detach from the patch (privileged). |
| `bool syncAttached(name)` | Refresh attached source from the user tool file (privileged). |
| `string saveAttachedAsTool(name, newName = "")` | Save an attached patch copy as a new user tool and rename attachment; returns created name. |

`ScriptInfo` properties: `name`, `description`, `tags`, `builtin`, `autorun`,
`enabled`, `favorite`, `inPatch`, `patchEnabled`, `patchAutorun`,
`sourceDiffers`, `hasOnTick`, `tickErrorCount`, `lastError`, `modified`.

Privilege notes: console runs are privileged; attached scripts, panel scripts
and MCP `rack_run_script`/`rack_run_tool` default to unprivileged. Writing,
deleting, renaming, importing, attaching or changing metadata requires a
privileged run or the explicit MCP tool. `Scripts.import` is named
`importTool` in AngelScript because `import` is a reserved keyword.

Running/enabling a tool starts a new script transaction, so it cannot be
invoked from inside a running AngelScript transaction. Use the Tools manager,
launcher, `:run <name>`, or MCP `rack_run_tool` / `rack_use_tool`;
`scripts.attach` + `rack_update_attached_script` (MCP) enables tick scripts.

## Rack and panel API related to Tools

- Launch/manage UI: `rack.navigate("tools")`,
  `rack.navigate("launcher")`, `rack.navigate("script", "editor")`,
  `:tools`, `:launcher`; `ui.get` reports `toolsManagerOpen`,
  `toolsManagerPage`, `toolLauncherOpen`.
- Presentation/panel from tools: `rack.setPresentation("name.as")`,
  `Subpatch.setPanel("name.as")`; tool examples resolve user folder first,
  then `res/tools/examples`.
- View management used by tools and presentations:
  `Rack.setPresentationView(name)` / `getPresentationView()` /
  `presentationViews()`, `Rack.setPanelView(id, name)` / `getPanelView(id)` /
  `panelViews(id)`, `Subpatch.get_panelView()` / `panelViews()` /
  `setPanelView(name)`, `Panel.addView/setView/renameView/removeView/
  moveView/duplicateView/view/viewCount/viewAt/hasView`,
  `Component.view`/`viewTarget`, `Component.view`/`viewTarget`.
- Presentation lifecycle: `Rack.getPresentationOpenOnLoad()` /
  `setPresentationOpenOnLoad(bool)`, `Rack.reloadPresentation()`,
  `Rack.reloadPanels()`, `Rack.get_focusSubpatchId()`.
- WYSIWYG operations from script: `Rack.createPanelDesign(...)` and
  `Rack.designOp(presentation, subpatchId, op, argsJson)`.

## MCP tools for Tools

Resources: `rack://tools` (catalog), `rack://scripts` (raw library),
`rack://script/{name}` (source), `rack://api` (manifest),
`rack://guide`.

| Tool | Arguments | Purpose |
| --- | --- | --- |
| `rack_list_tools` | *(none)* | Tools, examples, metadata, recent names and attached scripts (no source). |
| `rack_list_scripts` | *(none)* | Raw user/examples list + attached scripts. |
| `rack_read_script` | `name builtin?:bool` | Read tool/example source. |
| `rack_write_script` | `name source` | Overwrite/create a user tool. |
| `rack_write_new_tool` | `source name?` | Create a uniquely named tool. |
| `rack_delete_script` | `name` | Delete a user tool. |
| `rack_rename_script` | `oldName newName` | Rename a user tool. |
| `rack_copy_example_script` | `name` | Copy an example uniquely. |
| `rack_duplicate_tool` | `name builtin?:bool` | Duplicate tool/example; returns created name. |
| `rack_import_tool` | `path` | Import external `.as`; returns created name. |
| `rack_set_tool_metadata` | `name description? tags? favorite?` | Partial metadata update. |
| `rack_run_tool` | `name builtin?:bool privileged?:bool timeoutMs?:number` | Run tool once, returns `{ok,output,error,name,builtin,ms}`; records recent. |
| `rack_use_tool` | `name builtin?:bool autorun?:bool` | Duplicate example if needed, attach, enable/run once, record recent. |
| `rack_list_attached_scripts` | *(none)* | Attached scripts with state/sync fields. |
| `rack_attach_script` | `name autorun?:bool builtin?:bool` | Attach disabled. |
| `rack_detach_script` | `name` | Detach. |
| `rack_update_attached_script` | `name enabled?:bool autorun?:bool` | Enable/disable/autorun; enabling validates and runs once. |
| `rack_sync_attached_script` | `name` | Refresh patch source from tool file. |
| `rack_save_attached_as_tool` | `name newName?` | Save patch copy as new user tool. |
| `rack_editor_open` / `rack_editor_state` / `rack_editor_apply_edit` / `rack_editor_save` / `rack_editor_check` / `rack_editor_debug` | see `docs/agent/mcp.md` | Edit, save, check and debug tools/panel source. |

Also useful: `rack_navigate({interface:"tools"|"launcher"|"script", tab?})`,
`rack_get_panel`, `rack_get_presentation`, `rack_get_patch` (views/attachment
state), and `rack_run_script`.

## Workflows

### Create a new tool

1. In the app: **Tools → New tool** (or Command Palette → New tool), write
   `void main() { ... }`, save (`Cmd/Ctrl+S`).
2. Over MCP: `rack_write_new_tool({name:"my_tool.as", source:"void main() { println(\"hi\"); }"})`,
   then `rack_run_tool({name:"my_tool.as"})`.
3. Add metadata: `rack_set_tool_metadata({name:"my_tool.as", description:"...", tags:"demo", favorite:true})`.
4. Find it in My Tools / Command Palette (`Ctrl/Cmd+Shift+P`, type the name).

### Use a tool in the current patch

1. UI: Tools manager → select tool → **Use in patch** (examples are
   duplicated into My Tools first; the copy is attached and enabled).
2. MCP: `rack_use_tool({name:"on_tick.as", builtin:true, autorun:true})`.
3. Verify with `rack_list_tools` (`inPatch`, `patchEnabled`, `patchAutorun`)
   or `rack_list_attached_scripts`; sync after editing the file with
   `rack_sync_attached_script({name})`; save a patch-only copy with
   `rack_save_attached_as_tool({name, newName})`.

### Presentation / panel tool

1. Start from `presentation.as`, `views_demo.as` or `custom_panel.as`.
2. Group panel: `Subpatch.setPanel("views_demo.as")` or MCP
   `rack_set_panel({subpatchId, script:"views_demo.as"})`; check
   `rack_get_panel` (`built:true`, `views`, `activeView`, `error`).
3. Presentation: `Rack.setPresentation("presentation.as")` or MCP
   `rack_set_presentation({script:"presentation.as"})`; check
   `rack_get_presentation`; switch views with `rack_set_panel_view`; open
   designer with `rack_open_panel_designer`.

## Safety and troubleshooting

- Destructive: deleting/overwriting/renaming tools, detaching scripts,
  replacing panels/presentation, loading patches. Prefer duplicate/write-new
  or export before destructive edits; confirm with the user.
- Privileged actions are explicit MCP tools or console runs. Never ask for or
  expose the MCP token; server is loopback-only.
- If a tool fails to run: inspect `ok:false` + `error`/`output`; the run's
  transaction rolled back. Common causes: compile error, wrong handle type,
  privileged API in an unprivileged run, or calling `scripts.use`-like nested
  execution from inside a script (not available; run from Tools manager/MCP).
- If a panel tool fails: check `built:false` + `error` (`p.hp` missing for
  group panels, duplicate view/component names, >16 views, >256 components,
  256 KB source limit). Script-authored panels without a design open in the
  editor, not the WYSIWYG designer.
- If sync shows `sourceDiffers`: the file changed after attaching; run Sync
  patch copy or save a new tool copy.
- Smoke test expects **118 MCP tools** and **683 API entries**: run
  `python3 adapters/mcp/smoke_test.py`.
