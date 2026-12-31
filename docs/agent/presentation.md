# Root patch presentation mode

Presentation mode gives each **root patch** a dedicated, full-surface custom
interface — similar to Max's presentation mode. It is built on the same
AngelScript `Panel` / `Component` / `Macro` / `Canvas` foundations as
[group panels](custom-panels.md), but it is attached to the patch itself
rather than to a group, and fills the entire Rack viewport.

- One presentation interface per root patch (stored in the patch JSON as
  `"presentation": {name, source, values}`).
- Full surface: `p.width` and `p.height` are the live window surface size
  (including menu/toolbar area); `p.isPresentation == true`.
- Responsive: the panel script is rebuilt with the new `p.width`/`p.height`
  whenever the window/editor surface is resized. Saved macro/component values
  are restored across rebuilds.
- Same runtime limits, callbacks, Canvas drawing, event handling, bindings
  and undo/rollback rules as group panels.
- Presentation **active** state is a view toggle (not saved in the patch);
  F5 or the floating exit button returns to the normal Rack view.

Reference example: [`res/scripts/examples/presentation.as`](../../res/scripts/examples/presentation.as)
(responsive layout, macro, direct binding, custom Canvas scope).
Complete API reference: [`scripting-api.md`](scripting-api.md).

## Entering and leaving presentation mode

- **Keyboard**: `F5` or `Ctrl/Cmd+Shift+P` toggles presentation mode in the
  Rack window. `Esc` exits when the panel does not consume the key.
- **Toolbar**: the `Presentation mode` button (`layout-template` icon).
- **Menu**: **View → Presentation mode**.
- **Floating exit button**: drawn at the top-right of the presentation
  surface (`Exit (F5)`); clicking it leaves presentation mode.
- **Console**: `:presentation on`, `:presentation off`.
- **AngelScript**: `rack.presentationActive = true/false`.
- **MCP**: `rack_set_presentation_active({active: true|false})`.

If no presentation script is attached, presentation mode shows an empty
state with instructions; if the script fails to build, the build error and
`[presentation]` console message are shown. Loading another patch exits
presentation mode; clearing the presentation also exits it.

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
  `rack_set_presentation_active`.
- Source size limit is **256 KB** (same `kMaxPanelSource`); changing the
  source clears saved values; setting the same source keeps values.
  Attaching/clearing is recorded in undo history (`rack_undo`/`rack_redo`).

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
- `p.width` / `p.height` update on resize: the panel is rebuilt using the
  latest surface size. Layout from these values instead of hard-coded
  coordinates. Component/macro values persist via `panelValues`; script
  globals reset on rebuild (keep persistent data in macros/components or the
  `state` dictionary).
- Component coordinates are surface-local pixels with origin top-left.
  The floating exit pill occupies roughly the top-right
  `width - exitWidth - 12 .. width - 12`, `y = 12 .. 36`; keep critical
  controls clear of that corner or offset your layout accordingly.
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
- Values can be driven externally with `rack.setPresentationValue(name,
  value)` / MCP `rack_set_presentation_value` and read with
  `getPresentationValue` / `get_presentation`. `Subpatch.setMacro` is only for
  group panels.

## Group panels vs presentation panels

| | Group custom panel | Root presentation panel |
| --- | --- | --- |
| Stored in | group `subpatch` (`panelSource`, `panelHp`, `panelValues`) | patch root JSON `presentation` (`name`, `source`, `values`) |
| Target | collapsed group proxy in Eurorack view | full Rack window surface |
| Dimensions | fixed `hp * 15` x `340`, `p.hp` required (1..128) | dynamic `p.width` x `p.height`, `p.hp` ignored |
| Rebuilds on | source/name change or reload | source/name change, reload, **window resize** |
| Binding scope | group subtree modules | all modules in the patch |
| Toggle | panel always visible on collapsed group | presentation mode (F5 / MCP / API) |
| Attach API | `Subpatch.setPanel/ setPanelSource/ clearPanel` | `rack.setPresentation/ setPresentationSource/ clearPresentation` |
| MCP tools | `rack_set_panel`, `rack_get_panel`, ... | `rack_set_presentation`, `rack_get_presentation`, ... |
| `Panel.isPresentation` | `false` | `true` |

## Persistence and undo

- Saved patch JSON includes `presentation` only when non-empty:

  ```json
  {
    "presentation": {
      "name": "presentation.as",
      "source": "// AngelScript ...",
      "values": { "Master": 0.25 }
    }
  }
  ```

  It persists in `.vcv`/Rack patches and VST3 state (Document patch JSON).
- Changing/clearing the source pushes a snapshot history action; undo/redo
  restores metadata, source and values and reloads the panel.
- Control changes are `PanelValueAction` entries (undoable via console,
  Cmd+Z / `rack_undo`), same as group panels.
- Loading a patch or clearing the presentation exits presentation mode.

## Debugging

- Console shows `[presentation] <error>` messages and event errors.
- `rack.presentationError`, `rack.hasPresentation`, `rack.presentationName`,
  `rack.presentationActive`; MCP `rack_get_presentation` returns `has`,
  `built`, `active`, `name`, `source`, `values`, `width`, `height`, `error`.
- `rack_reload_panels` / `:presentation reload` rebuilds presentation and all
  group panels after editing source.
- Common errors:
  - `buildPanel` compile/runtime errors — check AngelScript syntax; macros
    require `onChange` callback names to exist; `bindParam` is available on
    both `Component` and `Macro`.
  - `No matching symbol` — verify method names against `scripting-api.md` /
    `rack://api`; e.g. use `p.width`/`p.height`, `p.isPresentation`.
  - Component overlap/positioning — read `p.width`/`p.height` and clamp.
  - `[presentation]` panel disabled after errors — fix script, then
    `:presentation reload` / MCP `rack_reload_panels`.
- MCP smoke test now expects 62 tools and 438 API entries; use
  `python3 adapters/mcp/smoke_test.py` and direct presentation tests:
  `rack_set_presentation` → wait one frame → `rack_get_presentation`
  (`built: true`, `error` absent) → `rack_set_presentation_value` →
  `rack_get_presentation_value` → `rack_set_presentation_active`.

## Limits and security

Presentation scripts run in the same unprivileged, in-process AngelScript
runtime as panel scripts (no `rack.savePatch`/script file writes, memory/stack/
call/time limits, transaction rollback). They have access to the live patch
through the same panel bindings and callbacks. Do not allocate heavy work in
draw callbacks; prefer simple geometry and let the panel rebuild on resize.
