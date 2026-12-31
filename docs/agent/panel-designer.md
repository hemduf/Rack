# Panel Designer (WYSIWYG for panels and presentations)

The Panel Designer edits the layout of a **group custom panel** or the **root
patch presentation interface** visually. It is not a separate UI engine: the
design is a JSON model stored in the patch, and every edit regenerates the
same AngelScript `buildPanel(Panel@ p)` source that the [custom panel](custom-panels.md)
and [presentation](presentation.md) runtimes compile and execute.

- Works for both targets: `presentation` (root full-surface interface, default)
  and `panel` (`subpatchId` group collapsed-proxy panel).
- Supports components, macros, parameter bindings, named views/pages and
  click navigation (`viewTarget`) without writing AngelScript.
- Edits apply live (preview rebuilds on the next UI step) and are undoable
  through normal Rack history (`Cmd/Ctrl+Z`, `Cmd/Ctrl+Shift+Z` / `Ctrl+Y`,
  `rack_undo` / `rack_redo`).
- Fully driveable from the UI, console, AngelScript and MCP.
- Existing script-authored panels (source without a design model) are **never
  overwritten silently**. Opening the designer on one shows a prompt with
  **Create editable design** (replaces the panel with an empty editable design,
  undoable) or **Cancel**.

Reference example: [`res/scripts/examples/presentation.as`](../../res/scripts/examples/presentation.as).
API reference: [`scripting-api.md`](scripting-api.md) (`Rack.*PanelDesign*`,
`Rack.openPanelDesigner`, `Panel.addView`, `Component.view`/`viewTarget`).

## Opening, previewing and closing

- **Toolbar**: pencil button (toggles the presentation designer), tooltip
  `Panel designer (F6)`.
- **Menu**: **View → Panel designer**.
- **Keyboard**: `F6` toggles presentation designer; `F5` previews (applies the
  design then leaves the designer and enters presentation mode for the root
  presentation, or closes to show the group panel); `Esc` clears the selection,
  then closes the designer; `F6` closes when the designer has focus.
- **Presentation view**: the floating **Edit** pill (next to **Exit (F5)**)
  leaves presentation mode and opens the presentation designer.
- **Group**: right-click the group/subpatch → **Edit in panel designer**.
- **Console (Script panel)**:
  - `:designer` or `:designer presentation` — open the presentation designer.
  - `:designer <subpatchId>` — open the designer for that group panel.
  - `:designer close` — close it.
- **AngelScript**:

  ```angelscript
  rack.openPanelDesigner(true, 0);          // root presentation
  rack.openPanelDesigner(false, subpatchId); // group panel
  rack.closePanelDesigner();
  bool open = rack.designerActive;
  ```

- **MCP**: `rack_open_panel_designer({target?, subpatchId?})`,
  `rack_close_panel_designer()`; `rack_get_panel_design` reports
  `designerActive`. Loading another patch or clearing the target panel closes
  the designer.

## Designer UI

The designer is a full-window overlay with three areas:

- **Top bar**: title, target badge (`Presentation` or `Group: <name>`),
  **Preview** (`F5`), **Undo**, **Redo**, **Close**.
- **Left palette**: nine component kinds — Knob, Slider, Button, Toggle, Label,
  LED, Meter, Display, Custom. Clicking adds one to the current view near the
  canvas center (offset to avoid stacking), selects it and opens the Component
  inspector tab.
- **Center canvas**: scaled/centered preview of the active design view. Click a
  component to select it; drag to move; drag a corner/edge handle to resize;
  arrow keys nudge by 1 (Shift+arrow by 8); `Delete`/`Backspace` removes the
  selected component. The canvas renders the live built panel (`Manager::drawPanel`)
  at the edit view, scaled to the viewport, with selection handles, name tag and
  design-bounds outline drawn on top; build errors are shown in the canvas and
  status line.
- **Right inspector** with three tabs:
  - **Component** — field editor for the selected component: label, X/Y, size/
    radius, font size (label), value, colors, macro link, view target,
    Visible/Enabled/Horizontal, bindings list (module, param, min, max, add/
    delete), Delete component. With nothing selected it edits panel metadata:
    title, background, accent, and either canvas width/height (presentation) or
    panel width in HP (group).
  - **Macros** — add/select/delete macros, rename (component references are
    updated), value, and the macro's parameter bindings.
  - **Views** — add/select/rename/delete views (at most 16, at least one
    remains); renaming updates `viewTarget` references; deleting clears
    references to the removed view.
- **Bottom status line**: contextual hint, validation/operation errors in the
  danger color, or a warning when the stored script was modified outside the
  designer.

Field edits commit on **Enter** or blur (focus loss); every committed edit
applies through `design.set` and pushes a history entry. Structural edits
(add/remove/rename/geometry changes) rebuild the runtime panel; resize drags
apply continuously. Undo/redo can also be triggered from the designer header
or keyboard, and external changes (MCP/console/undo) reload the designer state.

## Design JSON model (version 1)

The design is compact JSON, stored as a string in the patch (see
[Persistence](#persistence-and-undo)). Example:

```json
{
  "version": 1,
  "title": "Live Rig",
  "background": "#101418",
  "accent": "#4f8cff",
  "hp": 12,
  "canvasWidth": 1200,
  "canvasHeight": 800,
  "macros": [
    {
      "name": "Master",
      "value": 0.5,
      "bindings": [
        { "module": "VCV Audio 2", "moduleId": 0, "param": "Level", "min": 0.0, "max": 1.0 }
      ]
    }
  ],
  "views": [
    {
      "name": "Main",
      "components": [
        {
          "name": "level",
          "kind": "knob",
          "label": "Level",
          "x": 100, "y": 120, "w": 64, "h": 64,
          "horizontal": false,
          "fontSize": 9,
          "value": 0.5,
          "visible": true,
          "enabled": true,
          "color": "",
          "background": "",
          "macro": "Master",
          "viewTarget": "",
          "bindings": []
        }
      ]
    },
    { "name": "Page 2", "components": [] }
  ]
}
```

- **Top-level metadata**: `version` must be `1` (missing is treated as 1 by
  validation, present in created designs); `title` (≤128 chars),
  `background`/`accent` (≤64 chars, `#RGB`/`#RRGGBB`/`#RRGGBBAA` or names used
  by panel runtime); `hp` (1..128; required width for group panels, default 12
  for presentations where it is ignored at build); `canvasWidth`/
  `canvasHeight` (presentation reference layout size, 160..8192 × 120..8192;
  default 1024×720, `design.create` uses the current scene size).
- **`macros[]`**: `name` (1..64, unique), `value` 0..1, `bindings[]`.
- **`views[]`**: 1..16 views, each `name` (1..64, unique) and `components[]`.
- **Component fields**: `name` (1..64, unique across all views), `kind`
  (`knob`, `slider`, `button`, `toggle`, `label`, `led`, `meter`, `display`,
  `custom`), `label` (≤256), `x`/`y` (|value| ≤ 100000), `w`/`h` (knob/LED use
  `min(w,h)/2` as radius 3..200 / 2..100; label uses `fontSize` 4..128; other
  kinds positive ≤4096), `value` 0..1, `visible`, `enabled`, `horizontal`
  (slider), `fontSize`, `color`, `background`, `macro` (linked macro name),
  `viewTarget` (view name to activate on click), `bindings[]`.
- **Bindings**: `module` (module query string, ≤128), `moduleId` (integer > 0
  uses `bindId`), `param` (name/label/index string, ≤128), `min`, `max`
  (defaults 0 and 1, finite, |value| ≤ 1e6), max 32 per component/macro. An
  empty `module` with `moduleId` absent/0 generates `bindParam(param, min, max)`
  (first module in scope exposing that parameter); a non-empty `module`
  generates `bind(module, param, min, max)`. For the root presentation scope
  is all modules in the patch; for a group it is the group subtree.
- **Limits**: 256 components total, 64 macros, 32 bindings each, 16 views,
  generated script ≤256 KB. Invalid designs/operations are rejected with a
  clear error and leave the previous stored design untouched (operation-level
  changes are rolled back on validation failure).

### How the script is generated

`paneldesign::generateScript(design, presentation)` deterministically emits
`void buildPanel(Panel@ p)`:

- Presentation panels set title/colors, **do not set `p.hp`**, compute a
  uniform scale + centered offset from `canvasWidth`/`canvasHeight` to the
  live `p.width`/`p.height`, then place components in scaled surface
  coordinates. Group panels set `p.hp = <design hp>` and place components at
  their raw pixel coordinates (body height 340, width `hp*15`).
- Macros are created first (`p.addMacro`), then macro bindings.
- All views are declared with `p.addView(name)`. For each view the generator
  calls `p.setView(name)` before adding its components, applies component
  value/visible/enabled/colors/bindings/macro (`bindMacro`) and `viewTarget`,
  and finally restores the first view with `p.setView(firstView)`.
- Custom components are created with `p.addCustom(name, ...)`; their names are
  appended to the generated script (edit `panelSource` directly or use
  script-authored panels for custom drawing/event callbacks).
- The generated source carries a "Generated by Rack panel designer" header.
- Existing `panelValues` (group) / `values` (presentation) are **preserved**
  when the design is updated; matching component/macro names keep their
  runtime values. Values of removed names remain harmlessly stored but unused.

## Views (pages) and `viewTarget`

Views are named pages within one panel:

- During `buildPanel`, call `p.addView(name)` (max 16, unique 1..64 chars) to
  declare views, then `p.setView(name)` before adding components belonging to
  that view; `Component.view` assigns the current build view. Components with
  an empty `view` and panels without any views remain visible in all/no-view
  mode (plain panels keep working unchanged).
- At runtime only the active view's components are drawn, hit-tested, focused
  and receive key/text events. Switching views resets hover/press/drag/focus.
- `Component.viewTarget = "Page 2"` on a component: when the built-in click
  handler fires (`fireClick`), the component's `onClick` callback runs first,
  then the panel switches to the target view if it exists. Works for buttons/
  toggles and any clickable built-in component.
- Static API (script and MCP):
  - `Panel.view` (get/set), `Panel.viewCount`, `Panel.viewAt(i)`,
    `Panel.hasView(name)`, `Panel.setView(name)` — `setView` switches the
    runtime view via `Manager::setView` after build, returns false for unknown
    views or panels without views.
  - `Rack.setPresentationView(name)` and `Rack.setPanelView(subpatchId, name)`
    return true on success and false for an unknown view or subpatch (no
    exception; document dispatch/MCP returns an error).
  - MCP `rack_set_panel_view({target?, subpatchId?, name})` (default target
    `presentation`; for `target:"panel"` pass the group `subpatchId`) returns
    `true` or an MCP error for an unknown view.
  - Console/status doesn't expose active view name; use a follow-up call's
    return value or observe the UI.
- Views are design/runtime features of the same panel; view names are stored
  in the design `views[]` array and in generated `p.addView(...)` calls.

## Persistence and undo

- **Group panel**: the subpatch JSON stores `panelDesign` (compact design JSON
  string) next to `panelSource`, `panelName`, `panelHp`, `panelValues`.
- **Presentation**: root patch JSON `presentation` object stores `design`
  (design JSON string) next to `name`, `source`, `values`:

  ```json
  {
    "presentation": {
      "name": "presentation.as",
      "source": "// Generated by Rack panel designer...",
      "values": { "Master": 0.25 },
      "design": "{\"version\":1,...}"
    }
  }
  ```

  The MCP/document snapshot `rack_get_presentation` includes `design` (string)
  and `values`; `rack_get_patch` returns the presentation state.
- Copy/paste, patch save/load (`.vcv` and VST3 state) preserve both design JSON
  and generated source; loading rebuilds the panel and restores values.
- Every design update pushes a snapshot action (`PresentationSnapshotAction`
  for the root presentation, subpatch snapshot for groups), so undo/redo
  restores both `panelDesign` and regenerated `panelSource` and reloads the
  panel. Designer field/drag edits commit individually and are undoable.
- `design.create` resets the target to an empty design (undoable, like any
  other design update).

## AngelScript API

```angelscript
// Read the design model as compact JSON (returns "" if no design exists).
string json = rack.getPanelDesign(true, 0);           // presentation
string groupJson = rack.getPanelDesign(false, id);    // group panel

// Replace with a full design JSON string (validates, generates script,
// persists, reloads; invalid design raises a script error and rolls back)
rack.setPanelDesign(true, 0, json);

// Open/close the designer overlay
rack.openPanelDesigner(true, 0);
rack.openPanelDesigner(false, id);
rack.closePanelDesigner();
bool active = rack.designerActive;

// Switch view (returns true on success, false for an unknown view)
rack.setPresentationView("Page 2");
rack.setPanelView(id, "Alt");
```

`Rack.getPanelDesign` returns only the design JSON object string; for the full
wrapper (`{target, subpatchId, hasDesign, design, source, name, hp, synced,
built, designerActive, error?}`) use MCP `rack_get_panel_design` or document
dispatch `design.get`. Inside panel scripts: `Panel.addView`, `Panel.setView`,
`Panel.view`, `Panel.viewCount`, `Panel.viewAt`, `Panel.hasView`,
`Component.view`, `Component.viewTarget`. Events, macros, bindings and Canvas
are unchanged — see [`custom-panels.md`](custom-panels.md) and
[`presentation.md`](presentation.md). Granular operations are available
through document dispatch methods `design.get`, `design.create`, `design.set`,
`design.op`, `designer.open`, `designer.close`, `designer.get`,
`panels.setView`, `presentation.setView` (used by MCP and console;
`design.op` creates an empty design automatically when the target has none).

## MCP tools (19)

All design/designer tools accept `target` (`"presentation"` default, or
`"panel"` with `subpatchId`). Mutating design tools return
`{target, subpatchId, hasDesign, design, name, hp, synced, built,
designerActive, result?}` (no `source` for compactness; use
`rack_get_panel_design` for full source). `result` carries the changed
component/macro/binding/view or `true`.

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_get_panel_design` | `target? subpatchId?` | Read design model, generated source, `synced`/`built`/`error` and whether the designer overlay is open. |
| `rack_set_panel_design` | `design:object\|string name?` | Replace the design with a full JSON object or string; validates, regenerates source, stores (undoable) and reloads. |
| `rack_create_panel_design` | `name?` | Create a new empty editable design (current scene size for presentation; current HP for groups). |
| `rack_design_add_component` | `kind` required; `view? name? label? x? y? w? h? radius? fontSize? value? color? background? macro? viewTarget? horizontal? visible? enabled?` | Add a component to a view (default first view). Auto-names (`knob1`, ...) when `name` omitted; defaults per kind and centered placement. |
| `rack_design_update_component` | `name` required; `newName?` + any component field | Update a component; `newName` renames (duplicates rejected); `radius` sets `w`/`h` to `2*radius`. |
| `rack_design_remove_component` | `name` | Remove a component. |
| `rack_design_add_macro` | `name? value?` | Add a macro (default `Macro1`, value 0.5). |
| `rack_design_update_macro` | `name` required; `newName? value?` | Rename (updates component macro references) and/or set value. |
| `rack_design_remove_macro` | `name` | Remove a macro and clear component references to it. |
| `rack_design_add_binding` | `owner? (component\|macro) name module? moduleId? param? min? max?` | Add a binding (max 32). Empty `module`+`moduleId` uses `bindParam`; `module` uses `bind`; `moduleId` uses `bindId`. |
| `rack_design_update_binding` | `owner? name index module? moduleId? param? min? max?` | Update binding at `index`. |
| `rack_design_remove_binding` | `owner? name index` | Remove binding at `index`. |
| `rack_design_add_view` | `name?` | Add a view (max 16; default `View1`). |
| `rack_design_rename_view` | `name newName` | Rename view and update `viewTarget` references. |
| `rack_design_remove_view` | `name` | Remove view and its components (at least one view must remain); clears references. |
| `rack_design_update` | `title? background? accent? hp? canvasWidth? canvasHeight?` | Update panel metadata (presentation canvas size; group HP). |
| `rack_set_panel_view` | `target? subpatchId? name` | Switch the active presentation/group panel view. |
| `rack_open_panel_designer` | `target? subpatchId?` | Open the designer overlay for the target (`{active, target, subpatchId}`). |
| `rack_close_panel_designer` | *(none)* | Close the designer overlay. |

MCP workflow example (using the bundled presentation example as a starting
point, or from an empty design):

```json
// 1. Create presentation design, then add components/macro/view
{"tool":"rack_create_panel_design","arguments":{"target":"presentation"}}
{"tool":"rack_design_add_component","arguments":{"target":"presentation","kind":"knob","name":"level","label":"Level","x":100,"y":120,"w":64,"h":64}}
{"tool":"rack_design_add_macro","arguments":{"target":"presentation","name":"Master","value":0.5}}
{"tool":"rack_design_add_binding","arguments":{"target":"presentation","owner":"macro","name":"Master","module":"VCV Audio 2","param":"Level"}}
{"tool":"rack_design_update_component","arguments":{"target":"presentation","name":"level","macro":"Master"}}
{"tool":"rack_design_add_view","arguments":{"target":"presentation","name":"Page 2"}}
{"tool":"rack_design_add_component","arguments":{"target":"presentation","view":"Main","kind":"button","name":"next","label":"Next","x":100,"y":220,"w":90,"h":28,"viewTarget":"Page 2"}}
{"tool":"rack_design_add_component","arguments":{"target":"presentation","view":"Page 2","kind":"label","name":"title","label":"Page Two","x":120,"y":140,"fontSize":24}}
// 2. Verify build, switch view, preview in presentation mode
{"tool":"rack_get_panel_design","arguments":{"target":"presentation"}}   // built:true, synced:true, error absent
{"tool":"rack_set_panel_view","arguments":{"target":"presentation","name":"Page 2"}}
{"tool":"rack_set_presentation_active","arguments":{"active":true}}
{"tool":"rack_open_panel_designer","arguments":{"target":"presentation"}} // or click the Edit pill in presentation mode
```

For a group panel, pass `"target":"panel","subpatchId":<id>` on each call
(for example after `rack_group_modules`). Granular `rack_design_*` tools route
through document `design.op`, which automatically creates a default design
when the target has none (`rack_create_panel_design` is still recommended
first when you want explicit canvas size/HP initialization or a named script).

## End-to-end workflow

1. **Start from scratch**: open the presentation designer (`F6`, toolbar,
   `:designer`, or `rack_create_panel_design`), add macros/views/components.
2. **Bind**: add a macro or component binding (`module` query or `moduleId`
   for exact targeting; empty module uses `param` lookup in scope) and link
   components to macros with the `macro` field.
3. **Lay out**: drag/resize or set numeric fields; use canvas dimensions
   (presentation) for responsive design — the generated script scales the
   canvas uniformly to the live surface. Avoid the top-right exit/edit pill
   area (`width-~200 .. width-12`, `y 12..36`).
4. **Pages**: add views, assign components to the active view, set
   `viewTarget` on navigation buttons; test with `F5` preview or
   `rack_set_panel_view`.
5. **Persist**: save the patch; `panelDesign`/`presentation.design` and
   generated source travel with the patch and rebuild on load.
6. **Iterate**: reopen the designer anytime (group: right-click → Edit in
   panel designer; presentation: Edit pill or `F6`) — undo/redo is available
   throughout. For drawing/event logic beyond generated components, edit the
   panel source directly or use a script-authored panel (the designer warns
   when the script diverges: `synced:false`).

## Debugging

- `rack_get_panel_design` returns `hasDesign`, `design`, `source`, `synced`,
  `built`, `designerActive`, `error`.
  - `synced:false` with a design: stored `panelSource` differs from the
    generated script (edited outside the designer). The designer shows a
    warning; the next design edit regenerates and overwrites the source.
  - `built:false` with `error`: generated script failed to build; check names/
    limits (duplicate component or macro name, invalid binding, view missing)
    or console `[panel <name>]`/`[presentation]` errors.
  - A script-authored panel with no design reports `hasDesign:false`,
    `design:null`; opening the designer prompts before replacing it.
- Designer errors appear in the bottom status line (`design.op`/`design.set`
  text) and prevent invalid designs from being stored; the last valid design
  is restored in the editor.
- Console/script: `Rack.getPanelDesign`, `Rack.setPanelDesign`,
  `Rack.openPanelDesigner`, `Rack.closePanelDesigner`, `Rack.designerActive`,
  `Rack.setPresentationView`, `Rack.setPanelView`; document dispatch methods
  `design.*`/`designer.*`.
- MCP smoke test expects **81 tools** and **455 API entries**; after edits
  verify with `rack_get_panel_design` (`built:true`, `synced:true`) and a
  preview (`rack_set_presentation_active` or clicking the group proxy).
- UI checks are localized in all 7 languages (`Designer.*` keys); the
  designer uses Inter/Lucide/theme palette like the rest of the Rack UI.

## Limits and security

- Design edits run on the UI thread inside the Document; designs are validated
  before storage, generated scripts obey the same 256 KB / 256 components / 64
  macros / 32 bindings / 16 views limits and runtime budgets as hand-written
  panels (build 500 ms, draw/input timeouts, transaction rollback).
- Generated scripts are unprivileged panel scripts (no `rack.savePatch` or
  script file writes). Designs cannot run arbitrary code beyond the generated
  `buildPanel`; to add custom drawing/events use `panelSource`/AngelScript.
- Generating from JSON is deterministic; design JSON is compact with real
  precision 9 and string-escaped (`json_dumps` `JSON_COMPACT|JSON_ENCODE_ANY`).
- MCP design tools validate `target`/`subpatchId` (unknown subpatch fails) and
  respect the same validation and undo rules as the UI.
