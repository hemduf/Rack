# Root patch presentation mode

Presentation mode gives each **root patch** a dedicated, full-surface custom
interface — similar to Max's presentation mode. It is built on the same
AngelScript `Panel` / `Component` / `Macro` / `Canvas` foundations as
[group panels](custom-panels.md), but it is attached to the patch itself
rather than to a group, and fills the entire Rack viewport.

- One presentation interface per root patch (stored in the patch JSON as
  `"presentation": {name, source, values, design?, openOnLoad}`). The optional
  `design` string holds the WYSIWYG designer model; see
  [`panel-designer.md`](panel-designer.md). `openOnLoad` (boolean, default
  `false`) saves the toolbar checkbox that reopens presentation mode
  automatically when the patch loads.
- Full surface: `p.width` and `p.height` are the live window surface size
  (including menu/toolbar area); `p.isPresentation == true`.
- Responsive: the panel script is rebuilt with the new `p.width`/`p.height`
  whenever the window/editor surface is resized. Saved macro/component values
  are restored across rebuilds.
- Same runtime limits, callbacks, Canvas drawing, `CanvasImage` offscreen
  render cache, `Path` batched geometry, event handling, bindings and
  undo/rollback rules as group panels. Follow the **default rendering recipe**
  in [`custom-panels.md`](custom-panels.md#default-rendering-recipe-performance-by-default):
  cache static artwork in a guarded `CanvasImage`
  (`p.createImage` + `c.drawImage`, 4 Mpx / 4096 px limits, `bg.valid` direct
  fallback; the rebuild on resize recreates the cache at the new size), cache
  per-component static bases as sprites (`c.imageName`), batch repeated
  geometry once in reusable `Path` objects (`strokePath`/`fillPath`), use
  `textSpaced` instead of per-character loops, and benchmark
  `Panel.drawMs`/`CanvasImage` metrics. See
  [`performance.md`](performance.md).
- Presentation **active** state is a view toggle (not saved in the patch);
  F5 or the floating exit button returns to the normal Rack view. The
  `Open in presentation mode` checkbox in the top-right toolbar is saved per
  patch (`openOnLoad`); when checked, loading that patch enters presentation
  mode directly.
- Named views/pages are supported through `p.addView`/`setView`/
  `renameView`/`removeView`/`moveView`/`duplicateView`, `Component.view`/
  `viewTarget`, `rack.setPresentationView(name)` / `getPresentationView()` /
  `presentationViews()` and `rack.setPanelView(id, name)` / `getPanelView(id)`
  / `panelViews(id)`; see [Views and pages](#views-and-pages).

Reference example: [`res/tools/examples/presentation.as`](../../res/tools/examples/presentation.as)
(responsive layout, macro, direct binding, custom Canvas scope with a cached
offscreen static scope card and a batched Path waveform).
Complete API reference: [`scripting-api.md`](scripting-api.md).

## Entering and leaving presentation mode

- **Keyboard**: `F5` toggles presentation mode in the
  Rack window. `Esc` exits when the panel does not consume the key.
- **Toolbar**: the `Presentation mode` button (`layout-template` icon).
- **Menu**: **View → Presentation mode**.
- **Floating exit button**: drawn at the top-right of the presentation
  surface (`Exit (F5)`); clicking it leaves presentation mode.
- **Open in presentation mode checkbox**: left of the `Console` pill in the
  top-right toolbar; toggles `openOnLoad` (saved in the patch file, undoable).
  If checked when a patch is loaded, Rack enters presentation mode
  automatically after the patch finishes loading.
- **Edit pill**: next to the exit button (`Edit`), leaves presentation mode
  and opens the WYSIWYG Panel Designer (`panelDesignerOpen(true, 0)`).
- **Console pill**: next to the Edit pill (`Console`), toggles a **split view**
  with the Scripting panel (Console and Editor tabs, output, command input and
  its own resize splitter) docked at the bottom above the Rack footer. The
  presentation surface shrinks to the remaining top area and responsive panels
  are rebuilt with that reduced `p.width`/`p.height`, so custom AngelScript
  views reflow instead of being covered or clipped. Clicking the pill again
  (or the Scripting panel close button) returns to the full-surface
  presentation; split view is off by default when entering presentation mode.
  The editor never auto-binds a buffer silently: open the presentation source
  explicitly (Edit in Panel Designer switches to the script editor for
  script-authored panels; `rack_editor_open`, `:edit <name>`, or the Tools
  manager), and saved edits can be applied to the presentation. Tools are
  managed separately from Scripting (Tools menu / `Ctrl/Cmd+Shift+T` manager;
  `View → Command Palette…` / `Ctrl/Cmd+Shift+P` launcher).
- **Console**: `:presentation on`, `:presentation off`.
- **AngelScript**: `rack.presentationActive = true/false`.
- **MCP**: `rack_set_presentation_active({active: true|false})` and
  `rack_set_presentation_open_on_load({openOnLoad: true|false})` (persists
  the checkbox; patches reopen presentation mode automatically on load).

If no presentation script is attached, presentation mode shows an empty
state with instructions; if the script fails to build, the build error and
`[presentation]` console message are shown. Loading another patch exits
presentation mode, unless that patch has `openOnLoad: true` and a
presentation panel attached — then presentation mode opens automatically.
Clearing the presentation also exits it.

## Creating and attaching a presentation

Write an AngelScript script defining `buildPanel(Panel@ p)` (the same entry
point as group panels), then attach it to the root patch in any of these ways:

- **Console / Script panel**:
  - `:presentation use` — attach the current editor content (uses the script
    name field or editor name).
  - `:presentation set presentation.as` — attach a user script or bundled
    example by name.
  - `:presentation clear` — remove the interface (undoable).
  - `:presentation reload` — reload the presentation panel.
  - `:presentation` — show attached/built/active status.
- **AngelScript**:

  ```angelscript
  rack.setPresentation("presentation.as");            // user script or example
  rack.setPresentationSource("panel.as", source);     // inline source embedded in patch
  rack.clearPresentation();
  rack.presentationActive = true;                     // show presentation mode
  rack.setPresentationValue("Master", 0.25);
  double v = rack.getPresentationValue("Master");
  ```

- **MCP**: `rack_set_presentation({script?, source?, name?})`,
  `rack_get_presentation()`, `rack_clear_presentation()`,
  `rack_set_presentation_value`, `rack_get_presentation_value`,
  `rack_set_presentation_active`; WYSIWYG tools in
  [`panel-designer.md`](panel-designer.md): `rack_create_panel_design`,
  `rack_design_add_component`/`..._macro`/`..._binding`/`..._view`,
  `rack_set_panel_design`, `rack_get_panel_design`, `rack_set_panel_view`,
  `rack_open_panel_designer`, `rack_close_panel_designer`.
- Source size limit is **256 KB** (same `kMaxPanelSource`); changing the
  source clears saved values; setting the same source keeps values.
  Attaching/clearing is recorded in undo history (`rack_undo`/`rack_redo`).

### Designing a presentation visually (WYSIWYG)

Instead of writing AngelScript, the root presentation can be built and edited
with the Panel Designer:

- **UI**: press `F6`, use the presentation **Edit** pill, or choose **View → Panel
  designer**, or open the presentation view and click **Edit**. The overlay
  edits the presentation design with live preview, palette, inspector
  (component/macros/views), drag/resize and undo/redo; `F5` previews directly
  in presentation mode. See [`panel-designer.md`](panel-designer.md).
- **Console**: `:designer [presentation|close]`.
- **AngelScript / MCP**:

  ```angelscript
  rack.setPanelDesign(true, 0, designJson);       // full design model
  string json = rack.getPanelDesign(true, 0);     // includes source/build state
  rack.openPanelDesigner(true, 0);
  rack.setPresentationView("Page 2");
  string view = rack.getPresentationView();
  auto views = rack.presentationViews();
  bool autoOpen = rack.getPresentationOpenOnLoad();
  rack.setPresentationOpenOnLoad(true);
  rack.reloadPresentation();                         // or rack.reloadPanels()
  ```

  MCP: `rack_create_panel_design({target:"presentation"})` →
  `rack_design_add_component` / `rack_design_add_macro` /
  `rack_design_add_binding` / `rack_design_add_view` →
  `rack_get_panel_design` (`built:true`, `synced:true`) →
  `rack_set_presentation_active({active:true})`. Script equivalents:
  `rack.createPanelDesign(true, 0, name)` and
  `rack.designOp(true, 0, op, argsJson)` return the result JSON string.
- Presentation designs use `canvasWidth`/`canvasHeight` as a reference canvas;
  the generated `buildPanel` scales the layout uniformly to fit the live
  `p.width`/`p.height` and centers it (letterboxed if aspect ratios differ).
  Place controls away from the top-right toolbar area (the `Open in
  presentation mode` checkbox plus `Console`/`Edit`/`Exit` pills occupy about
  470 px, `y = 12..36`).
- `panelValues`/`values` are preserved across design updates for names that
  remain; design edits are undoable snapshot actions.
- Existing script-authored presentations (source without `design`) are kept
  intact; opening the designer switches to the script editor on the presentation source.

### Panel contract

```angelscript
void buildPanel(Panel@ p) {
    // p.isPresentation == true
    p.background = "#0b0e14";     // optional, defaults to theme panel
    p.accent = "#4f8cff";
    p.title = "Rack Presentation";

    double W = p.width;           // live full-surface width in pixels
    double H = p.height;          // live full-surface height in pixels

    Macro@ master = p.addMacro("Master", 0.5);
    master.bindParam("Level");    // first module in the whole patch exposing "Level"
    Component@ knob = p.addKnob("Level", W * 0.5 - 32, H * 0.5 - 32, 32);
    knob.bindMacro(master);

    Component@ scope = p.addCustom("scope", 40, H - 160, W - 80, 120);
    scope.onDraw = "drawScope";
}
```

- **Do not set `p.hp`** for presentation panels; it is not required and is
  ignored (width/height come from `p.width`/`p.height`). Setting `p.hp` is
  harmless but unnecessary.
- `p.width` / `p.height` update on resize and when split view with the Script
  panel is toggled or resized: the panel is rebuilt using the latest surface
  size (the top presentation area in split view, not the whole window). Layout
  from these values instead of hard-coded coordinates. Component/macro values
  persist via `panelValues`; script globals reset on rebuild (keep persistent
  data in macros/components or the `state` dictionary).
- Component coordinates are surface-local pixels with origin top-left.
  The floating `Open in presentation mode` checkbox plus `Console` / `Edit` /
  `Exit` pills occupy roughly the top-right ~470 px (`y = 12 .. 36`); keep
  critical controls clear of that corner or offset your layout accordingly.
- All `Panel.add*` / `addMacro` calls are only valid inside `buildPanel`.
  Same limits: 256 components, 64 macros, 32 bindings each, names 1..64.
  Build timeout 500 ms; draw 10 ms panel / 12 ms component; input callbacks
  30 ms; timeout or 3 errors disable callbacks for the instance.
- Bindings: with `subpatchId = 0`, module queries search **all modules in the
  patch** (root and subpatches). `bindParam(param, min, max)` / `bind("", param, min, max)`
  picks the first module exposing that parameter; explicit module query,
  `bindId`, `bind(Module@)` work across the patch. Parameter ranges are
  normalized 0..1.
- Callbacks and events are identical to group panels: `onPanelDraw`,
  `onPanelMouse`, `onPanelKey`, `onPanelText`; component `onDraw/onMouse/
  onKey/onText/onWheel/onClick/onChange`; `Macro.onChange`; `Canvas` API;
  `MouseEvent`/`KeyEvent`/`TextEvent`; `hasShift`/`hasCtrl`/`hasAlt`,
  `keyCode`, `rgba`, `themeColor`. Input callbacks execute in Rack history
  transactions and roll back on error/timeout.
- **Audio monitors**: use `rack.audio.source(name, moduleId, portId, mode)`
  plus `p.addAudioView(kind, name, x, y, w, h, source)` to place built-in
  real-time `oscilloscope`, `waveform`, `spectrum`, `spectrogram`, `loudness`,
  `vu` or `stereometer` views in a presentation (or group panel). Analysis
  options are component properties (`fftSize`, `scale`, `smoothing`,
  `trigger`, `cycles`, `displayMode`, `orientation`, `tilt`, `calDb`,
  `historyColumns`, `overlay`, `peakHistory`, `waveformLoop`,
  `waveformSpeed`). Sources may tap any output port of the patch. See
  [`audio-analysis.md`](audio-analysis.md).
- Values can be driven externally with `rack.setPresentationValue(name,
  value)` / MCP `rack_set_presentation_value` and read with
  `getPresentationValue` / `get_presentation`. `Subpatch.setMacro` is only for
  group panels.
- **Views/pages**: declare with `p.addView(name)` (max 16, unique 1..64
  chars), manage during `buildPanel` with `p.renameView(old, new)`,
  `p.removeView(name)` (at least one view remains), `p.moveView(name, index)`
  and `p.duplicateView(name, newName)` (returns the new name; components are
  cloned with unique names). Assign components with `Component.view` (the
  active build view) and set `Component.viewTarget = "Other"` on buttons/
  toggles to switch after click. Switch programmatically with `p.setView(name)`
  at runtime, `rack.setPresentationView(name)` (AngelScript) or
  `rack_set_panel_view({target:"presentation", name})` (MCP). Inspect with
  `p.view`, `p.viewCount`, `p.viewAt(i)`, `p.hasView(name)`,
  `rack.getPresentationView()`, `rack.presentationViews()`,
  `rack.getPanelView(id)`, `rack.panelViews(id)`, or MCP
  `rack_get_presentation`/`rack_get_panel` (`activeView`, `views`,
  `viewCount`). Only the active view is drawn/hit-tested/focused; switching
  resets focus/hover/drag. See `res/tools/examples/views_demo.as`.

## Group panels vs presentation panels

| | Group custom panel | Root presentation panel |
| --- | --- | --- |
| Stored in | group `subpatch` (`panelSource`, `panelHp`, `panelValues`, `panelDesign?`) | patch root JSON `presentation` (`name`, `source`, `values`, `design?`, `openOnLoad`) |
| Target | collapsed group proxy in Eurorack view | full Rack window surface |
| Dimensions | fixed `hp * 15` x `340`, `p.hp` required (1..128) | dynamic `p.width` x `p.height`, `p.hp` ignored |
| Rebuilds on | source/name change or reload | source/name change, reload, **window resize** |
| Binding scope | group subtree modules | all modules in the patch |
| Toggle | panel always visible on collapsed group | presentation mode (F5 / MCP / API) |
| WYSIWYG designer | `:designer <id>`, right-click group → Edit in panel designer, `rack_open_panel_designer({target:"panel", subpatchId})` | `F6` / `:designer` / Edit pill, `rack_open_panel_designer()` |
| Attach API | `Subpatch.setPanel/ setPanelSource/ clearPanel` | `rack.setPresentation/ setPresentationSource/ clearPresentation` |
| MCP tools | `rack_set_panel`, `rack_get_panel`, `rack_set_panel_view`, design tools (`target:"panel"`) | `rack_set_presentation`, `rack_get_presentation`, `rack_set_panel_view`, design tools (`target:"presentation"`) |
| `Panel.isPresentation` | `false` | `true` |

## Persistence and undo

- Saved patch JSON includes `presentation` only when non-empty:

  ```json
  {
    "presentation": {
      "name": "presentation.as",
      "source": "// AngelScript ...",
      "values": { "Master": 0.25 },
      "design": "{\"version\":1,...}",
      "openOnLoad": true
    }
  }
  ```

  `design` is present only when the presentation is managed by the WYSIWYG
  Panel Designer. It persists in `.vcv`/Rack patches and VST3 state (Document
  patch JSON).
- Changing/clearing the source pushes a snapshot history action; undo/redo
  restores metadata, source, values and design and reloads the panel. Design
  updates use the same snapshot action (`update presentation design`).
- Control changes are `PanelValueAction` entries (undoable via console,
  Cmd+Z / `rack_undo`), same as group panels.
- Loading a patch exits presentation mode unless the loaded patch has
  `openOnLoad: true` (and a presentation panel), in which case presentation
  mode reopens automatically. Toggling the toolbar checkbox is undoable and
  marks the patch dirty. Clearing the presentation exits presentation mode.

## Debugging

- Console shows `[presentation] <error>` messages and event errors.
- `rack.presentationError`, `rack.hasPresentation`, `rack.presentationName`,
  `rack.presentationActive`; MCP `rack_get_presentation` returns `has`,
  `built`, `active`, `name`, `source`, `values`, `design?`, `openOnLoad`,
  `width`, `height`, `activeView`, `views`, `viewCount`, `error`. WYSIWYG state: `rack_get_panel_design({target:"presentation"})`
  returns `hasDesign`, `design`, `source`, `synced`, `built`,
  `designerActive`, `error`; `rack.setPanelDesign` / `getPanelDesign`,
  `rack.openPanelDesigner` / `closePanelDesigner` (`rack.designerActive`).
- Views: `rack_set_panel_view` / `rack.setPresentationView` return false (MCP
  error) for unknown view names; inspect `rack.getPresentationView()`,
  `rack.presentationViews()`, `rack.getPanelView(id)`, `rack.panelViews(id)`,
  `Subpatch.get_panelView()`/`panelViews()` or MCP `rack_get_presentation`/
  `rack_get_panel` (`activeView`, `views`, `viewCount`). Check console
  `[presentation]` errors if a generated design fails to build.
- `rack_reload_panels` / `:presentation reload` / `rack.reloadPanels()` rebuilds
  presentation and all group panels after editing source;
  `rack.reloadPresentation()` rebuilds only the presentation. Focused subpatch
  id is `rack.get_focusSubpatchId()` (property `focusSubpatchId`).
- Common errors:
  - `buildPanel` compile/runtime errors — check AngelScript syntax; macros
    require `onChange` callback names to exist; `bindParam` is available on
    both `Component` and `Macro`.
  - `No matching symbol` — verify method names against `scripting-api.md` /
    `rack://api`; e.g. use `p.width`/`p.height`, `p.isPresentation`.
  - Component overlap/positioning — read `p.width`/`p.height` and clamp.
  - `[presentation]` panel disabled after errors — fix script, then
    `:presentation reload` / MCP `rack_reload_panels`.
- MCP smoke test expects **130 tools** and **713 API entries**; use
  `python3 adapters/mcp/smoke_test.py` and direct presentation tests:
  `rack_set_presentation` → wait one frame → `rack_get_presentation`
  (`built: true`, `error` absent) → `rack_set_presentation_value` →
  `rack_get_presentation_value` → `rack_set_presentation_active`.
- WYSIWYG checks: `rack_create_panel_design` → add components/macro/binding/
  views → `rack_get_panel_design` (`built:true`, `synced:true`) →
  `rack_set_panel_view` → `rack_set_presentation_active(true)` → click a
  `viewTarget` button or switch view again; save/load verifies `design` and
  values survive. See [`panel-designer.md`](panel-designer.md).

## Limits and security

Presentation scripts run in the same unprivileged, in-process AngelScript
runtime as panel scripts (no `rack.savePatch`/script file writes, memory/stack/
call/time limits, transaction rollback). They have access to the live patch
through the same panel bindings and callbacks. Do not allocate heavy work in
draw callbacks; prefer simple geometry and let the panel rebuild on resize.
