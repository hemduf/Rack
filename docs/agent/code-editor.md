# Scripting code editor

The Scripting panel Editor tab edits AngelScript files (My Tools and bundled
examples), patch-attached scripts and inline panel/presentation scripts.
Tool management (catalog, metadata, favorites, import/export, run/use in patch,
attached-script sync) lives in the dedicated **Tools** manager/Command Palette,
not in the Scripting tabs; see [`mcp.md`](mcp.md#tools-scripts-and-scripting-api)
and the `rack-tools` skill. Scripting tabs are Console and Editor (`:script`,
`rack_navigate({interface:"script", tab:"console"|"editor"})`).

## Editing

- Multiple buffers open as tabs in the Editor tab; the session (open tabs, cursor,
  scroll, dirty drafts) is restored on startup via `script-editor-draft.json` in the
  user directory. Dirty buffers prompt before closing, reloading or quitting.
- Text undo/redo is independent of the Rack patch history:
  `Cmd/Ctrl+Z` / `Cmd/Ctrl+Shift+Z` (or `Ctrl+Y` on Linux/Windows).
- `Cmd/Ctrl+S` saves (or applies a panel script), `Cmd/Ctrl+Enter` runs/applies,
  `Cmd/Ctrl+Shift+C` checks compilation without executing.
- Enter auto-indents; Tab/Shift+Tab indent/outdent the selected lines; `Cmd/Ctrl+/`
  toggles `//` comments; brackets and quotes auto-close and matching brackets are
  highlighted. `Shift+Alt+F` formats the current buffer.
- `Cmd/Ctrl+F` opens Find, `Cmd/Ctrl+H` opens Find & Replace (with `Aa`, `W`, `.*`
  toggles and Replace / Replace All). `Cmd/Ctrl+G` goes to a line (`:N`), and
  `Cmd/Ctrl+P` opens the editor command palette (commands, tool catalog,
  `:line` and `@symbol` jumps, snippets). The global Command Palette is
  `Ctrl/Cmd+Shift+P` (**View → Command Palette…**, `rack.navigate("launcher")`);
  it exposes every menu bar entry (File, Edit/selection, View, Tools, Engine,
  Help and dynamic submenus) through the shared `Command`/`MenuSink` model,
  with check state and disabled state; the Tools manager is
  `Ctrl/Cmd+Shift+T` (`rack.navigate("tools")`).
- `F12` or `Cmd/Ctrl+Click` goes to the definition of a local symbol;
  `Cmd/Ctrl+Space` opens completion from keywords, locals, snippets, API globals
  and members after `.` (with documentation/details); hovering an identifier shows
  its API documentation and typing a call shows signature help.
- `Cmd/Ctrl++` / `Cmd/Ctrl+-` / `Cmd/Ctrl+0` adjust the editor font size (persisted in
  `script-editor-prefs.json`).

## Diagnostics

Errors and warnings from Run, Apply, Check and runtime exceptions are parsed into
line/column diagnostics. They are underlined in the editor, listed in the
clickable Problems strip and can be clicked in the Console to jump to the source.

## Debugger

- Click the gutter (or press `F9`) to toggle a breakpoint.
- `F5` starts debugging or continues to the next breakpoint; `Shift+F5` stops.
- `F10` steps over, `F11` steps into, `Shift+F11` steps out.
- While paused, the current line is highlighted, the Editor debug strip shows up to
  four lines of call stack/current-frame local variables, and the Console receives
  cumulative output plus the full stack and variable list. Debug execution runs
  inside a document transaction that is committed on completion (flushing deferred
  `savePatch()` requests) or rolled back on stop/error.

## MCP

`rack_editor_state`, `rack_editor_diagnostics`, `rack_editor_check`,
`rack_editor_open`, `rack_editor_apply_edit`, `rack_editor_save` and
`rack_editor_debug` expose the active buffer, diagnostics, breakpoints,
saving/applying and debugger control to MCP clients. Tool catalog operations
use `rack_list_tools`, `rack_run_tool`, `rack_use_tool`,
`rack_set_tool_metadata`, `rack_sync_attached_script` and
`rack_save_attached_as_tool`.
`rack_editor_state` includes `debugActive`, `debugLine` and `breakpoints`;
`rack_editor_debug` supports `start`, `continue`, `stepOver`, `stepInto`,
`stepOut`, `stop` and `state`, returning paused line, call stack, local
variables and output.
