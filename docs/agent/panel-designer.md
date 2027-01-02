# Panel Designer (WYSIWYG for panels and presentations)

The Panel Designer / Layout Builder edits the layout of a **group custom
panel** or the **root patch presentation interface** visually. It is not a
separate UI engine: the design is a JSON model stored in the patch, and every
edit regenerates the same AngelScript `buildPanel(Panel@ p)` source that the
[custom panel](custom-panels.md) and [presentation](presentation.md) runtimes
compile and execute. Design version 2 adds embedded image assets, `image` and
`filmstrip` components, layers, drag & drop wiring, views overview, grid/snap
and picker-based ergonomics.

- Works for both targets: `presentation` (root full-surface interface, default)
  and `panel` (`subpatchId` group collapsed-proxy panel).
- Supports components, macros, parameter bindings, named views/pages,
  click navigation (`viewTarget`), embedded images/filmstrips and built-in
  real-time audio monitors without writing AngelScript.
- Audio monitor components (`oscilloscope`, `waveform`, `spectrum`,
  `spectrogram`, `loudness`, `vu`, `stereometer`) read real patch signals
  through named `audioSources[]` taps; the Source picker lists every output
  port of every module in the patch (group panels included).
- Edits apply live (preview rebuilds on the next UI step) and are undoable
  through normal Rack history (`Cmd/Ctrl+Z`, `Cmd/Ctrl+Shift+Z` / `Ctrl+Y`,
  `rack_undo` / `rack_redo`).
- Fully driveable from the UI, console, AngelScript and MCP.
- Existing script-authored panels (source without a design model) are **not
  opened in the WYSIWYG designer**: trying to open the designer (presentation
  Edit pill, `F6`, group menu, `:designer`, MCP `rack_open_panel_designer`,
  `Rack.openPanelDesigner`) switches to the **script editor** with the panel's
  AngelScript source loaded for that target (undoable `Save`/`Run` applies the
  edited source to the panel and reports build errors; `Reload` restores the
  stored source). The panel is never overwritten silently.

Reference example: [`res/tools/examples/presentation.as`](../../res/tools/examples/presentation.as).
API reference: [`scripting-api.md`](scripting-api.md) (`Rack.*PanelDesign*`,
`Rack.openPanelDesigner`, `Panel.addView`, `Component.view`/`viewTarget`).

## Opening, previewing and closing

- **Presentation toolbar**: the presentation button toggles presentation, and
  its **Edit** pill opens the panel designer (the former dedicated toolbar
  pencil button was removed). The Pages panel is always visible at the top of
  the left sidebar and lists every view/page with a thumbnail; the overview
  button (`layout-grid`) shows all pages as a grid and lets you pick one to
  edit; `+` adds a page.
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

## Layout Builder and drag & drop

- **Pages panel (left sidebar, top)**: lists every page/view with a mini
  preview; click a row to edit it, drag a row (or an overview card) onto the
  canvas or a button/toggle to wire navigation. Drag a palette/parameter onto
  a page row to create the component in that page.
- **Floating component toolbar (bottom-center of the canvas)**: 18 draggable
  kinds (`knob`, `slider`, `button`, `toggle`, `label`, `led`, `meter`,
  `display`, `custom`, `image`, `filmstrip`, plus the audio monitors
  `oscilloscope`, `waveform`, `spectrum`, `spectrogram`, `loudness`, `vu`,
  `stereometer`) drawn as vector glyphs with tooltips, plus **Import image or
  filmstrip**. Click adds at the centre; drag drops at the pointer position
  (snapped to grid). Drag the toolbar grip or background to move the toolbar
  anywhere over the canvas.
- **Audio monitor inspector**: audio kinds get an **Audio** section with a
  **Source** picker listing each module's output ports in the whole patch
  (updates the design `audioSources[]` entry with `moduleId`, `portId`,
  `portName` and channel mode) plus kind-specific controls (FFT size,
  smoothing, trigger, cycles, scale, orientation, columns, VU calibration).
  Audio monitors are rendered live in the designer and preview; they do not
  use parameter bindings or macros.
- **Left sidebar tabs (Layers / Patch)**:
  - **Layers**: all components of the current page, topmost first, with eye
    (visibility) and lock (editor lock) toggles. Drag rows to reorder layers
    (z-order = order in `views[].components[]`); click a row to select it.
  - **Patch**: modules in scope (whole patch for presentation, subtree for a
    group) with live parameters. Click a parameter to create a bound knob at
    the centre; drag it onto:
    - **canvas/page row** → bound Knob with the parameter label;
    - **an existing component** → adds a direct binding (`moduleId` + param);
    - **a macro row / “Add macro” zone** → adds binding to that macro, or
      creates an auto-named macro (`Macro1`…) with the binding.
- **Macros tab**: every macro is a row (also a drag source). Drag a macro onto
  a component to link `component.macro`; the first button is a drop zone for
  creating a new macro from a parameter drag.
- **Drop feedback**: highlighted target outline, drag ghost label, and status
  errors on invalid targets. Compound gestures (create control + binding,
  create macro + binding, asset + component) are one atomic history entry.

### Multi-selection, alignment and smart guides

- **Select multiple components**: Shift/Cmd(Ctrl)-click on the canvas or in the
  Layers list toggles components in the selection; dragging on empty canvas
  draws a rubber-band marquee that selects every intersecting component
  (Shift/Cmd adds to the current selection); `Cmd/Ctrl+A` selects all unlocked
  visible components. Clicking a selected component keeps the group and drags
  all selected components together with one atomic history entry. `Delete` /
  `Backspace` removes all selected components.
- **Inspector alignment toolbar**: alignment buttons (left, horizontal centers,
  right, top, vertical centers, bottom), distribute horizontally/vertically
  (enabled for 3+ selected components; equal gaps preserving outer edges) and
  z-order buttons (bring to front, bring forward, send backward, send to back).
  With a single component selected, alignment is relative to the page/artboard
  bounds; with 2+ components it aligns relative to the selection bounding box.
  All alignment/distribute/arrange operations are single undoable history
  actions. The multi-selection inspector also shows the combined `X/Y` steppers
  (moves the whole selection) and editable `W/H` steppers: changing `W` or `H`
  scales the whole unlocked selection proportionally around its top-left
  (one undoable action). Corner handles on the union box resize a multi-selection
  directly: rectangular components scale position and size, knobs/LEDs keep
  their square aspect (scaled by the smaller axis), labels scale position and
  font size; hold **Shift** for uniform scaling anchored at the opposite corner.
  Locked components are excluded from resize/move transforms.
- **Smart guides**: while dragging or resizing, component edges and centers
  snap to the edges/centers of other components and to the artboard
  edges/center (within ~6 screen px) and draw magenta alignment guides; axes
  without a guide fall back to grid snapping. Hold **Alt/Option** to disable
  both guides and grid snapping.
- **Multi-property inspector**: with 2+ components selected, the Component
  inspector exposes batch controls in **Appearance** (Value, Color, Background,
  Opacity — applied to the unlocked selected components whose kind supports
  the field) and **Interaction** (Visible, Enabled, Locked, Horizontal for
  sliders, Invert frames for images/filmstrips; Locked applies to all selected
  components so a locked group can be unlocked). Mixed values display `—` and
  mixed checkboxes show an indeterminate dash; clicking a checkbox sets every
  target component to the opposite of "all checked". Color/background use the
  swatch menu. Every batch edit is one atomic undoable history action.
- **Multi-selection canvas overlay**: each selected component gets a blue
  outline; the selection union box shows a blue `N selected` tag, `W × H`
  dimensions tag and white corner resize handles.

### Clipboard and edit commands

- **Edit menu** (top bar `Edit` button and right-click on the canvas/layers):
  Cut, Copy, Paste, Paste in place, Duplicate, Delete selection, Select all,
  with platform shortcut hints.
- **Shortcuts**: `Cmd/Ctrl+C` copy, `Cmd/Ctrl+X` cut, `Cmd/Ctrl+V` paste,
  `Cmd/Ctrl+Shift+V` paste in place, `Cmd/Ctrl+D` duplicate, `Cmd/Ctrl+A`
  select all unlocked visible components, `Delete`/`Backspace` delete.
- **Cross-page clipboard**: copy/cut components on one page, switch to another
  page (Pages panel) and paste; the editor clipboard survives page switches,
  designer close/reopen and Rack restarts. Component fields are preserved
  (label, geometry, value, colors, visibility/enabled/locked/horizontal, macro
  link, view target, bindings, image/filmstrip asset/fit/opacity/behavior/
  frames/columns/rows/invert), with fresh globally unique names.
- **System clipboard + persistence**: copying/cutting writes the same JSON
  payload (`format:"rack-panel-designer-clipboard"`) to the OS clipboard and to
  `designer-clipboard.json` in Rack's user directory. Pasting reads the OS
  clipboard when it contains a valid Panel Designer payload (e.g. copied from
  another Rack instance), otherwise falls back to the persisted editor
  clipboard; unrelated OS text never clears the internal clipboard. This makes
  the clipboard shareable across instances and durable across restarts.
- **Paste placement**: first paste into another page lands in place; repeated
  pastes and same-page pastes offset by two grid steps. **Paste in place**
  always keeps original coordinates; **Duplicate** creates offset copies
  without touching the clipboard. Referenced assets travel with the snapshot
  (existing identical assets are reused, conflicting ids are remapped); macro
  or view-target references that do not exist in the destination design are
  cleared safely. Each paste/duplicate is one undoable history action and the
  new copies become the selection.

### Grid and snapping

- Top-left canvas chips: `Grid` toggle (`G`), `Snap` toggle, and grid size menu
  (`4 / 8 / 10 / 16 / 32 px`, default 8; persisted in Rack settings).
- Snapping applies to moving, resizing, creation and drops (smart alignment
  guides take precedence over the grid on aligned axes). Hold **Alt/Option**
  for free placement; `Shift+arrows` nudges 8 px, `Cmd/Ctrl+arrows` nudges one
  grid step, arrows nudge 1 px. Grid is shown only in edit mode.

### Images, filmstrips and KnobMan import

- **Import** button (or Image/Filmstrip palette kinds) opens a file dialog for
  PNG/JPEG/BMP/GIF (≤2 MB, dimensions ≤4096). A horizontal square-frame strip
  (`width = N × height`) offers **Static image**, **Filmstrip knob**,
  **Filmstrip slider**, **Filmstrip toggle** (KnobMan-style exports work with
  auto frame count); otherwise static image or 1-frame filmstrip.
- Assets are embedded in the design (`assets:[{id,name,format,width,height,data}]`
  base64, max 32 assets / 2 MB each / 8 MB total) so panels stay portable in
  `.vcv` and VST3 state. Runtime caches textures per NVG context.
- **Image**: static bitmap with `fit` (`stretch|contain|cover`), `opacity`,
  click-through (never blocks input behind it).
- **Filmstrip**: sprite sheet with `frames`, `columns`, `rows`, `behavior`
  (`static|knob|slider|toggle|button`), `invert`, `fit`, `opacity`. `value`
  selects the frame (`floor(value*frames)`, clamped); interactive behaviors
  reuse knob/slider drag, wheel, double-click reset, toggle/button click,
  bindings/macros/viewTarget.
- **KnobMan**: export a horizontal filmstrip PNG, import it, choose
  **Filmstrip knob**, then drag a patch parameter onto it (or select it and
  use **Choose parameter…**). Baked rotation is preserved.

## Designer UI

The designer is a full-window overlay with a Figma-like dark neutral chrome
(independent from the Rack theme: `#1e1e1e` canvas, `#2c2c2c` panels, `#383838`
fields, `#0d99ff` blue accent, white/secondary text):

- **Top bar**: app title, target badge (`Presentation` or `Group: <name>`),
  primary blue **Preview** (`F5`), icon **Undo** / **Redo** / **Close** with
  tooltips.
- **Left sidebar**: Pages panel on top (thumbnail rows, overview + add page
  buttons), then underline tabs **Layers / Patch** (see Layout Builder above).
- **Floating component toolbar**: rounded panel with shadow, drag grip, 11
  component-kind glyph buttons with hover tooltips, separator and import
  button; draggable by its grip/background.
- **Center canvas**: rounded `#1e1e1e` viewport with a soft drop shadow behind
  the artboard and a scaled/centered preview of the active design page. Click a
  component to select it; drag to move; drag a corner/edge handle to resize;
  arrow keys nudge by 1 (Shift+arrow by 8); `Delete`/`Backspace` removes the
  selected component. Selection uses a blue outline, white square handles, a
  blue name tag above and a blue `W × H` dimensions tag below the selection;
  hovering a component draws a thin blue outline; build errors are shown in
  the canvas and status line.
- **Right inspector** (full height, underline tabs, scrollable sections with
  separators and pinned delete footer) — selection header, alignment/order
  icon toolbar, then Figma-style compact sections with paired `X/Y`, `W/H`
  stepper fields (`−` / `+` segments, no free numeric typing) and two-column
  checkboxes. Three tabs:
  - **Component** — sectioned into **Layout** (label, X/Y, size/radius/font
    size), **Appearance** (value, colors, asset/fit/opacity/behavior/frame
    fields), **Interaction** (visible/enabled/locked/horizontal, macro, view
    target, move to view), **Bindings**; selectors and steppers instead of raw
    reference text:
    label/title free text, numeric steppers (− / +), color swatches/palette
    menus, macro/viewTarget pickers, module→parameter menus, range presets
    (0–100 %, 0–50 %, 50–100 %, invert), visible/enabled/locked/horizontal,
    image/filmstrip fields (asset, fit, opacity, behavior, frames, columns,
    rows, invert), bindings list and **Choose parameter…** / **Move to view…**
    pickers, Delete component. With nothing selected it edits panel metadata:
    title, background/accent swatches, canvas width/height or HP steppers.
    The inspector is scrollable (mouse wheel). No domain identifiers, module
    queries, hex colors, min/max or geometry have to be typed.
  - **Macros** — all macros without a display cap; add (also a drop zone),
    drag a macro onto a component, select, rename, value stepper, picker-based
    bindings, delete.
  - **Views** — all views (at most 16, at least one remains); add, select,
    rename, duplicate, move up/down, delete; renaming updates `viewTarget`
    references, deleting clears references. The views strip and overview grid
    give one-click switching between all views.
- **Bottom status line**: contextual hint, validation/operation errors in the
  danger color, or a warning when the stored script was modified outside the
  designer.

Field edits commit on **Enter** or blur (focus loss); every committed edit
applies through `design.set` and pushes a history entry. Structural edits
(add/remove/rename/geometry changes) rebuild the runtime panel; resize drags
apply continuously. Undo/redo can also be triggered from the designer header
or keyboard, and external changes (MCP/console/undo) reload the designer state.

## Design JSON model (version 2, v1 compatible)

The design is compact JSON, stored as a string in the patch (see
[Persistence](#persistence-and-undo)). Example:

```json
{
  "version": 2,
  "assets": [],
  "title": "Live Rig",
  "background": "#101418",
  "accent": "#4f8cff",
  "hp": 12,
  "canvasWidth": 1200,
  "canvasHeight": 800,
  "audioSources": [
    { "name": "vca", "label": "Main VCA", "moduleId": 5592770251209570, "portId": 0, "portName": "Channel", "channelMode": "mono" }
  ],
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
        },
        {
          "name": "scope",
          "kind": "oscilloscope",
          "label": "OUTPUT",
          "x": 220, "y": 120, "w": 360, "h": 140,
          "source": "vca",
          "trigger": "zero-crossing",
          "cycles": 2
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
- **`audioSources[]`**: named audio taps for monitor components, up to 16 entries `{name,label,moduleId,portId,portName,channelMode}`. `name` is unique 1..64; `channelMode` is one of `mono`, `left`, `right`, `mid`, `side`, `stereo`; `moduleId`/`portId` identify a module output port (0/0 means unbound/offline).
- **`macros[]`**: `name` (1..64, unique), `value` 0..1, `bindings[]`.
- **`views[]`**: 1..16 views, each `name` (1..64, unique) and `components[]`.
- **Component fields**: `name` (1..64, unique across all views, no control
  chars), `kind` (`knob`, `slider`, `button`, `toggle`, `label`, `led`, `meter`,
  `display`, `custom`, `image`, `filmstrip`, `oscilloscope`, `waveform`,
  `spectrum`, `spectrogram`, `loudness`, `vu`, `stereometer`), `label` (≤256), `x`/`y`
  (|value| ≤ 100000), `w`/`h` (knob/LED use `min(w,h)/2` as radius 3..200 /
  2..100; label uses `fontSize` 4..128; other kinds positive ≤4096), `value`
  0..1, `visible`, `enabled`, `locked` (editor-only), `horizontal` (slider),
  `fontSize`, `color`, `background`, `macro` (must exist in `macros`),
  `viewTarget` (must exist in `views`), `bindings[]`. Image/filmstrip add
  `asset` (existing asset id), `fit`, `opacity` 0..1, `invert`; filmstrip adds
  `frames`, `columns`, `rows`, `behavior`. Audio kinds require `source`
  (existing `audioSources[].name`) and accept `fftSize` (1024..16384),
  `scale` (`log`/`linear`/`mel`), `smoothing` (0..1), `displayMode` (`both`,
  `bars`, `line`, `integrated`, `momentary`, `short-term`, `rms-fast`,
  `rms-slow`, `all`), `trigger` (`free`, `zero-crossing`, `pitch-follow`),
  `cycles` (1..8), `colorMode` (`static`, `rgb`, `multiband`), `orientation`
  (`horizontal`, `vertical`), `tilt`, `historyColumns` (16..256), `calDb`,
  `overlay` (`none`, `peak`, `note`, `freq`, `dbhznote`), `peakHistory`,
  `waveformLoop`, `waveformSpeed`. Version 1 designs remain valid.
- **`assets[]`**: optional image table (version 2), up to 32 entries
  `{id,name,format,width,height,data}`; id `[A-Za-z0-9_-]{1,64}` unique, width/
  height 1..4096, base64 data valid ≤2 MB decoded, total ≤8 MB.
- **Bindings**: `module` (module query string, ≤128), `moduleId` (integer > 0
  uses `bindId`), `param` (name/label/index string, ≤128), `min`, `max`
  (defaults 0 and 1, finite, |value| ≤ 1e6), max 32 per component/macro. An
  empty `module` with `moduleId` absent/0 generates `bindParam(param, min, max)`
  (first module in scope exposing that parameter); a non-empty `module`
  generates `bind(module, param, min, max)`. For the root presentation scope
  is all modules in the patch; for a group it is the group subtree.
- **Limits**: 256 components total, 64 macros, 32 bindings each, 16 views,
  16 audioSources, generated script ≤256 KB. Invalid designs/operations are rejected with a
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
- Audio sources are emitted as `rack.audio.source(name, moduleId, portId, channelMode)` calls (recreating named taps on panel build). Audio monitor components are created with `p.addAudioView(kind, name, x, y, w, h, source)` and their audio options (`fftSize`, `scale`, `smoothing`, `displayMode`, `trigger`, `cycles`, `colorMode`, `orientation`, `tilt`, `historyColumns`, `calDb`, `overlay`, `peakHistory`, `waveformLoop`, `waveformSpeed`) are assigned as component properties.
- Macros are created first (`p.addMacro`), then macro bindings. Components
  always receive their design `.name`; images/filmstrips use
  `p.addImage(name,x,y,w,h,asset)` and
  `p.addFilmstrip(name,label,x,y,w,h,asset,frames,columns,rows,behavior)` plus
  `.fit/.opacity/.invert`; generated presentation geometry is clamped to
  runtime limits for extreme canvas scales.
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
    views or panels without views. During `buildPanel` manage the list with
    `Panel.renameView(old, new)`, `Panel.removeView(name)`, `Panel.moveView(name,
    index)` and `Panel.duplicateView(name, newName)` (clones components with
    unique names, returns the new name; at least one view remains).
  - `Rack.setPresentationView(name)` / `Rack.setPanelView(subpatchId, name)`
    return true on success and false for an unknown view or subpatch (no
    exception; document dispatch/MCP returns an error). Read state with
    `Rack.getPresentationView()`, `Rack.presentationViews()`,
    `Rack.getPanelView(id)`, `Rack.panelViews(id)` and
    `Subpatch.get_panelView()` / `Subpatch.panelViews()` /
    `Subpatch.setPanelView(name)`.
  - WYSIWYG operations from AngelScript: `Rack.createPanelDesign(presentation=
    true, subpatchId=0, name="")` and `Rack.designOp(presentation, subpatchId,
    op, argsJson="")` return the operation result JSON string (same ops as
    `rack_design_*`).
  - MCP `rack_set_panel_view({target?, subpatchId?, name})` (default target
    `presentation`; for `target:"panel"` pass the group `subpatchId`) returns
    `true` or an MCP error for an unknown view. `rack_get_panel` and
    `rack_get_presentation` return `activeView`, `views` and `viewCount`;
    `rack_get_subpatch` includes `panelActiveView`/`panelViews`.
  - Document dispatch `panels.views({target?, subpatchId?})` returns
    `{target, subpatchId, built, activeView, views, viewCount, hasViews}`.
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

// Switch/inspect views (setView* return true; getters read active/list)
rack.setPresentationView("Page 2");
rack.setPanelView(id, "Alt");
string current = rack.getPresentationView();
auto views = rack.presentationViews();
auto groupViews = rack.panelViews(id);

// Create a design and apply one operation from script
string created = rack.createPanelDesign(true, 0, "panel.as");
string result = rack.designOp(true, 0, "addView", "{\"name\":\"Third\"}");
```

`Rack.getPanelDesign` returns only the design JSON object string; for the full
wrapper (`{target, subpatchId, hasDesign, design, source, name, hp, synced,
built, designerActive, activeView, error?}`) use MCP `rack_get_panel_design` or document
dispatch `design.get`. Inside panel scripts: `Panel.addView`, `Panel.setView`,
`Panel.renameView`, `Panel.removeView`, `Panel.moveView`,
`Panel.duplicateView`, `Panel.view`, `Panel.viewCount`, `Panel.viewAt`,
`Panel.hasView`, `Component.view`, `Component.viewTarget`. Events, macros, bindings and Canvas
are unchanged — see [`custom-panels.md`](custom-panels.md) and
[`presentation.md`](presentation.md). Granular operations are available
through document dispatch methods `design.get`, `design.create`, `design.set`,
`design.op`, `designer.open`, `designer.close`, `designer.get`,
`panels.setView`, `presentation.setView` (used by MCP and console;
`design.op` creates an empty design automatically when the target has none).

## MCP tools (29)

All design/designer tools accept `target` (`"presentation"` default, or
`"panel"` with `subpatchId`). Mutating design tools return
`{target, subpatchId, hasDesign, design, name, hp, synced, built,
designerActive, activeView, result?}` (no `source` for compactness; use
`rack_get_panel_design` for full source). `result` carries the changed
component/macro/binding/view or `true`.

| Tool | Arguments | Description |
| --- | --- | --- |
| `rack_get_panel_design` | `target? subpatchId?` | Read design model, generated source, `synced`/`built`/`error` and whether the designer overlay is open. |
| `rack_set_panel_design` | `design:object\|string name?` | Replace the design with a full JSON object or string; validates, regenerates source, stores (undoable) and reloads. |
| `rack_create_panel_design` | `name?` | Create a new empty editable design (current scene size for presentation; current HP for groups). |
| `rack_design_add_component` | `kind` required; `view? name? label? x? y? w? h? radius? fontSize? value? color? background? macro? viewTarget? horizontal? visible? enabled?` plus audio fields `source? moduleId? portId? channelMode? fftSize? scale? smoothing? displayMode? trigger? cycles? colorMode? orientation? tilt? historyColumns? calDb? overlay? peakHistory? waveformLoop? waveformSpeed?` | Add a component to a view (default first view). Kinds include the 7 audio monitors; audio kinds auto-create/reuse an `audioSources[]` entry, using `moduleId`/`portId`/`channelMode` when supplied. Auto-names (`knob1`, ...) when `name` omitted; defaults per kind and centered placement. |
| `rack_design_update_component` | `name` required; `newName?` + any component field including audio options/source | Update a component; `newName` renames (duplicates rejected); `radius` sets `w`/`h` to `2*radius`. |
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
| `rack_design_add_asset` | `id? name? format? width height data` | Embed a base64 image asset in the design. |
| `rack_design_remove_asset` | `id` | Remove an unused asset. |
| `rack_design_add_audio_source` | `name? label? moduleId? portId? portName? channelMode?` | Add an `audioSources[]` tap entry (max 16; unique name; channelMode mono/left/right/mid/side/stereo). |
| `rack_design_update_audio_source` | `name newName? label? moduleId? portId? portName? channelMode?` | Update/rename a tap entry; renaming updates component `source` references. |
| `rack_design_remove_audio_source` | `name` | Remove a tap entry from `audioSources[]`. |
| `rack_design_move_layer` | `name view? index?` | Reorder a layer/component in a view or move it to another view. |
| `rack_design_move_component` | `name view` | Move a component to another view. |
| `rack_design_duplicate_component` | `name newName? view? x? y?` | Duplicate a component with a unique name. |
| `rack_design_duplicate_view` | `name newName?` | Duplicate a view and its components. |
| `rack_design_move_view` | `name index` | Reorder a view in the list. |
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

1. **Start from scratch**: open the presentation designer (`F6`, presentation Edit pill,
   `:designer`, or `rack_create_panel_design`), add macros/views/components.
2. **Bind**: add a macro or component binding (`module` query or `moduleId`
   for exact targeting; empty module uses `param` lookup in scope) and link
   components to macros with the `macro` field.
3. **Lay out**: drag/resize or set numeric fields; use canvas dimensions
   (presentation) for responsive design — the generated script scales the
   canvas uniformly to the live surface. Avoid the top-right exit/edit pill
   area (`width-~470 .. width-12`, `y 12..36`, including the
   `Open in presentation mode` checkbox).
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

MCP images/filmstrips: `rack_design_add_asset` → `rack_design_add_component`
(`kind:"image"`/`"filmstrip"`, `asset`, frame layout/behavior) →
`rack_get_panel_design` (`built:true`) → set value to select frames. Layers:
`rack_design_move_layer` / `rack_design_move_component` /
`rack_design_duplicate_component` / `rack_design_duplicate_view` /
`rack_design_move_view`.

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
    `design:null`; `rack_open_panel_designer` / `Rack.openPanelDesigner` switch
    to the script editor (`scriptEditor:true`) instead of opening the designer.
- Designer errors appear in the bottom status line (`design.op`/`design.set`
  text) and prevent invalid designs from being stored; the last valid design
  is restored in the editor.
- Console/script: `Rack.getPanelDesign`, `Rack.setPanelDesign`,
  `Rack.openPanelDesigner`, `Rack.closePanelDesigner`, `Rack.designerActive`,
  `Rack.setPresentationView`, `Rack.setPanelView`; document dispatch methods
  `design.*`/`designer.*`.
- MCP smoke test expects **130 tools** and **713 API entries**; after edits
  verify with `rack_get_panel_design` (`built:true`, `synced:true`) and a
  preview (`rack_set_presentation_active` or clicking the group proxy).
  For audio monitors, check the Source picker or `audioSources[]` when a
  component shows `NO SIGNAL` / offline.
- Audio tap metadata can be patched directly with
  `rack_design_add_audio_source`, `rack_design_update_audio_source` and
  `rack_design_remove_audio_source` (internal ops `addAudioSource`,
  `updateAudioSource`, `removeAudioSource`).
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
