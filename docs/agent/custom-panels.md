# Custom group panels (AngelScript UI)

A group/subpatch can render a scripted **custom front panel** in the Eurorack
view when it is collapsed to its proxy. Panels are AngelScript modules built
in-process by the same runtime as the scripting API: they declare components,
macros and parameter bindings in `buildPanel(Panel@ p)`, optionally draw with
the low-level NanoVG `Canvas` API, and receive mouse/keyboard/text events.
Panel source is stored in the patch, so panels travel with a `.vcv`/Rack patch.

Reference example: [`res/scripts/examples/custom_panel.as`](../../res/scripts/examples/custom_panel.as).
Full API manifest: [`scripting-api.md`](scripting-api.md) (`Panel`, `Component`,
`Macro`, `Canvas`, `MouseEvent`, `KeyEvent`, `TextEvent`).
WYSIWYG editing (layout JSON, macros/bindings/views, live preview, generated
script): [`panel-designer.md`](panel-designer.md).

> **Root patch full-surface interfaces** use the same `Panel` API in
> **presentation mode** (`p.isPresentation == true`, live `p.width`/`p.height`,
> no `p.hp`). See [`presentation.md`](presentation.md) for the dedicated root
> patch view, F5 toggle, persistence and MCP/AngelScript APIs.

## Attaching and detaching

- **Rack UI**: right-click a group → **Custom Panel** (choose a script from
  the library/examples, or edit the panel script in the Script panel).
- **Console / script**:

  ```angelscript
  rack.subpatch(id).setPanel("custom_panel.as");          // user script, then bundled examples
  rack.subpatch(id).setPanelSource("panel.as", source);   // inline source embedded in the patch
  rack.subpatch(id).clearPanel();
  rack.subpatch(id).setPanelHp(12);                       // stored width; script p.hp wins at build
  ```

- **MCP**: `rack_set_panel` (`{subpatchId, script|source, name?, hp?}`),
  `rack_get_panel`, `rack_clear_panel`, `rack_reload_panels`,
  `rack_set_panel_hp`, `rack_set_panel_value`, `rack_get_panel_value`.
- A panel is shown on the collapsed group proxy. It does not replace module
  panels inside the group; expanding the group shows its modules normally.
- **WYSIWYG designer**: right-click the group → **Edit in panel designer**, or
  console `:designer <subpatchId>`, AngelScript
  `rack.openPanelDesigner(false, subpatchId)` / MCP
  `rack_open_panel_designer({target:"panel", subpatchId})`. Granular design
  tools (`rack_create_panel_design`, `rack_design_add_component`,
  `rack_design_add_macro`, `rack_design_add_binding`, `rack_design_add_view`,
  `rack_set_panel_design`, `rack_get_panel_design`, ...) accept
  `{target:"panel", subpatchId}`. A group with a designer model stores
  `panelDesign` alongside `panelSource`; existing script-authored panels open
  in the script editor (editing `panelSource` directly, undoable) instead of
  the WYSIWYG designer and are never overwritten silently.

## Panel contract

```angelscript
void buildPanel(Panel@ p) {
    p.hp = 12;              // REQUIRED: 1..128 HP (12 HP = 180 px)
    p.title = "Mini Voice"; // optional metadata
    p.background = "#1b1e26";
    p.accent = "#4f8cff";
    ...
}
```

- `p.hp` **must** be set in `buildPanel` (`1..128`). Missing or out-of-range
  HP fails the build with `Panel must specify its HP width with p.hp = N (1..128)`.
- Body size is `p.width = hp * 15` px and `p.height = 340` px (Rack 3U height
  minus the 40 px group header); all component/panel coordinates are
  body-local (origin top-left).
- `buildPanel` runs once per panel instance (timeout 500 ms, with rollback on
  error). It may only add components/macros/views and configure the panel.
- Named views/pages: call `p.addView(name)` (max 16, unique 1..64 chars), then
  `p.setView(name)` before adding components for that view; `Component.view`
  reflects/sets the active build view. At runtime only the active view is
  drawn/hit-tested/focused; `Component.viewTarget = "ViewName"` switches after
  a built-in click (after `onClick`). Runtime switch:
  `p.setView(name)` / `Subpatch`-scoped `rack.setPanelView(subpatchId, name)` /
  MCP `rack_set_panel_view({target:"panel", subpatchId, name})`. Inspect with
  `p.view`, `p.viewCount`, `p.viewAt(i)`, `p.hasView(name)`. Panels without
  views (and components with empty `view`) behave as before.
- Limits: 256 components, 64 macros, 32 bindings per component/macro, 256 KB
  panel source (`kMaxPanelSource`), names 1..64 chars, labels up to 256
  chars. Adding components outside `buildPanel`
  returns `NULL` and reports a script error.
- Components and macros are named. Components added with `addKnob` etc. get
  auto names (`knob1`, `slider1`, …) unless created via `addCustom(name, …)`;
  names are unique per panel and are used for persistence and
  `Subpatch.getMacro`/`setMacro` access.

## Components

All `Panel.add*` methods return a `Component@` handle (or `NULL` on error).
`Panel@`, `Component@`, `Macro@` and `Canvas@` handles are refcounted: handles
kept in globals, script objects or the shared `state` dictionary stay valid
(the object is retained) even after a panel reload; a stale panel loses its
runtime links (`manager = NULL`, canvas invalidated) so methods fail safely
instead of dangling. `MouseEvent@`, `KeyEvent@` and `TextEvent@` remain valid
only for the duration of their callback.

| Constructor | Kind | Geometry | Notes |
| --- | --- | --- | --- |
| `p.addKnob(label, x, y, radius = 14)` | `knob` | `x,y` top-left of square, width/height `2*radius` | Drag to change 0..1; double-click resets to `0.5`. |
| `p.addSlider(label, x, y, w, h, horizontal = false)` | `slider` | rectangle | Vertical by default; drag to change 0..1; double-click resets to `0.5`. |
| `p.addButton(label, x, y, w, h)` | `button` | rectangle | Momentary: `value` is `1` while pressed, `0` on release. Use `onClick`. |
| `p.addToggle(label, x, y, w, h)` | `toggle` | rectangle | Click flips `value` between `0` and `1`; `onClick`/`onChange`. |
| `p.addLabel(text, x, y, size = 10, color = "")` | `label` | `x,y` top-left, size 4..128 | Static text; `label` holds the text. |
| `p.addLed(label, x, y, radius = 5, color = "")` | `led` | square `2*radius`, radius 2..100 | Intensity from `value` 0..1 (use `bindMacro` or set `value`). |
| `p.addMeter(label, x, y, w, h, color = "")` | `meter` | rectangle | Level bar from `value` 0..1. |
| `p.addDisplay(label, x, y, w, h)` | `display` | rectangle | Value box showing label/value. |
| `p.addCustom(name, x, y, w, h)` | `custom` | rectangle | Full script drawing + event handling via callbacks. |
| `p.addAudioView(kind, name, x, y, w, h, source)` | audio monitor | rectangle | Built-in real-time audio view (`oscilloscope`, `waveform`, `spectrum`, `spectrogram`, `loudness`, `vu`, `stereometer`) bound to a named `AudioSource`; configure with component audio properties. |

Component properties (AngelScript property syntax maps to `get_`/`set_`):
`name`, `label`, `kind`, `x`, `y`, `width`, `height`, `value`, `visible`,
`enabled`, `color`, `background`, `hovered`, `pressed`, `dragging`, `macro`,
`view`, `viewTarget`, `bindingCount`, and callback names `onDraw`, `onMouse`,
`onKey`, `onText`, `onWheel`, `onClick`, `onChange`.
Audio monitor components add: `audioSource`, `fftSize`, `scale`, `smoothing`,
`displayMode`, `trigger`, `cycles`, `colorMode`, `orientation`, `tilt`,
`historyColumns`, `calDb`, `overlay`, `peakHistory`, `waveformLoop`,
`waveformSpeed`.

Audio monitor example:

```angelscript
void buildPanel(Panel@ p) {
    p.hp = 24;
    rack.audio.source("vca", 5592770251209570, 0, "mono");
    Component@ scope = p.addAudioView("oscilloscope", "scope", 4, 20, 172, 110, "vca");
    scope.trigger = "zero-crossing";
    scope.cycles = 2;
    Component@ spec = p.addAudioView("spectrum", "spec", 180, 20, 172, 110, "vca");
    spec.fftSize = 2048;
    spec.scale = "log";
    spec.smoothing = 0.5;
}
```

See [`audio-analysis.md`](audio-analysis.md) for `rack.audio`, `AudioSource`,
`AudioSnapshot` fields and the analysis limits.

- Setting `w.value` from script propagates to bindings/macro and is undoable
  (when not inside `buildPanel`); `onChange` runs with the new value.
- `w.visible = false` hides and disables hit-testing; `w.enabled = false`
  keeps it visible but ignores built-in interaction.
- `w.mousePress` etc. are not methods; event state is `hovered`/`pressed`/
  `dragging`.
- Bindings: `bind(moduleQuery, param, min = 0, max = 1)`,
  `bindId(moduleId, param, min, max)`, `bindParam(param, min, max)` (first
  module in the group exposing that parameter), `bindMacro(Macro@)`.
  Module queries match full name, model name, slug, `plugin:slug`, or numeric
  id. `param` is a parameter name, label or index. Values are mapped to the
  parameter's **scaled 0..1** range. `clearBindings()` removes all bindings.
- Reading numeric properties returns the current normalized value; the bound
  parameter value is reflected back each frame when not dragging/pressed.

## Macros and parameter bindings

A `Macro` is a panel-owned virtual 0..1 control that can drive several module
parameters and components:

```angelscript
Macro@ tone = p.addMacro("Tone", 0.5);
tone.onChange = "onToneChange";
tone.bind("VCO-1", "Frequency", 0.0, 1.0);
tone.bindId(moduleId, "Pulse Width", 0.2, 0.8);

Component@ knob = p.addKnob("Tone", 8, 14, 14);
knob.bindMacro(tone);        // component mirrors/drives the macro
```

- `Macro` API: `name`, `value`, `pressed`, `onChange`, `bind(...)`,
  `bindId(...)`, `clearBindings()`, `bindingCount`. The WYSIWYG designer
  stores the same binding model as JSON (`module`/`moduleId`/`param`/`min`/
  `max`, max 32 each) and links components via `macro`/`bindMacro`.
- Up to 32 parameter bindings per macro/component. Multiple bindings are
  applied in order; `min`/`max` clamp the mapped scaled value.
- Macro/component values persist per group (`info.panelValues`) and are
  restored after rebuild; restored macro values are applied to bound
  parameters without pushing history. Unsaved macros initialize from their
  first bound parameter when possible.
- External control: `Subpatch.setMacro(name, value)` / `getMacro(name)`,
  MCP `rack_set_panel_value` / `rack_get_panel_value`. Setting a value runs
  the same propagation and `onChange` callback.

## Canvas drawing

Panel-level `onPanelDraw(Panel@ p, Canvas@ c)` and custom component
`onDraw` receive a `Canvas` with local coordinates (for components, origin is
the component's top-left and available size is `c.width`/`c.height`).

- State: `save()` / `restore()` (max 16 nested saves), `reset()`,
  `translate`, `rotate` (radians), `scale`, `alpha` (0..1), `clipRect`.
- Paint: `setFill`, `setStroke`, `setStrokeWidth`, `setLineCap`,
  `setLineJoin`, linear/radial gradients for fill and stroke.
- Shapes: `fillRect`, `strokeRect`, `fillRoundRect`, `strokeRoundRect`,
  `fillCircle`, `strokeCircle`, `line`.
- Paths: `beginPath`, `moveTo`, `lineTo`, `quadTo`, `cubicTo`, `arc`,
  `closePath`, `fill`, `stroke`.
- Text: `setTextAlign(h, v)` (`0/1/2` = left/center/right, top/middle/bottom),
  `setFontWeight(weight)` (>= 600 semibold), `text(text, x, y, size, color, align = -1)`,
  `textWidth`, `textHeight`.
- Icons: `icon(name, x, y, size, color)` draws a bundled Lucide icon (e.g.
  `"scan"`, `"settings"`, `"play"`), tinted with the color.
- Colors: `#RGB`, `#RRGGBB`, `#RRGGBBAA`, basic names or `"transparent"`;
  helpers `rgba(r, g, b, a)` and `themeColor("bg"|"panel"|"panelAlt"|
  "header"|"controlBg"|"controlHover"|"border"|"borderStrong"|"separator"|
  "text"|"muted"|"accent"|"accentText"|"accentSoft"|"danger"|"grid")`.
  Empty color arguments use the current paint/theme defaults.
- Drawing callbacks are time-limited (10 ms panel draw, 12 ms component
  draw) and errors are recorded; drawing state is reset between callbacks.
  Avoid heavy loops in draw callbacks; prefer simple geometry.

## Callbacks and events

All callbacks are top-level AngelScript functions in the panel module,
referenced by name via string properties or found by convention.

Panel-level:

```angelscript
void onPanelDraw(Panel@ p, Canvas@ c) {}
bool onPanelMouse(Panel@ p, MouseEvent@ e) { return false; }
bool onPanelKey(Panel@ p, KeyEvent@ e) { return false; }
bool onPanelText(Panel@ p, TextEvent@ e) { return false; }
```

Override names with `p.onDraw`, `p.onMouse`, `p.onKey`, `p.onText`. A missing
default panel callback is optional. Panel mouse is called when no component
handled the event (and for drags started on the panel background).

Component callbacks:

```angelscript
void onDraw(Panel@ p, Canvas@ c, Component@ w) {}        // w.onDraw = "onDraw"
bool onMouse(Panel@ p, Component@ w, MouseEvent@ e) {}   // w.onMouse
bool onKey(Panel@ p, Component@ w, KeyEvent@ e) {}       // w.onKey
bool onText(Panel@ p, Component@ w, TextEvent@ e) {}     // w.onText
bool onWheel(Panel@ p, Component@ w, MouseEvent@ e) {}   // w.onWheel
void onClick(Panel@ p, Component@ w[, double value]) {}  // w.onClick
void onChange(Panel@ p, Component@ w, double value) {}   // w.onChange
void onMacroChange(Panel@ p, double value) {}            // macro.onChange
```

- `onClick` and `onChange` may omit the trailing value parameter (e.g.
  `void onReset(Panel@ p, Component@ w)`); returning a value is optional for
  draw/click/change callbacks, booleans for input callbacks.
- `onChange` runs when a user or script changes the value (including macro
  propagation); `onClick` runs on click/press for buttons/toggles. Do not
  trigger redundant history edits inside `onChange` loops.
- Event return `true` or setting `e.consumed = true` consumes the event and
  stops fallback/panel dispatch. Component `onMouse` is called first; if it
  returns true, built-in interaction is skipped.
- Built-in behaviours apply when no callback consumes the event: knob/slider
  drag (vertical drag; hold Shift for fine-tuning), wheel
  adjust on knobs/sliders, double-click reset to 0.5, button/toggle press
  state and click.
- `MouseEvent`: `x`, `y` (component-local inside component callbacks,
  panel-local otherwise), `panelX`, `panelY`, `dx`, `dy`, `scrollX`,
  `scrollY`, `button` (0 left, 1 right, 2 middle), `action`, `mods`,
  `press`, `release`, `move`, `dragging`, `wheel`, `doubleClick`, `consumed`.
  Helpers `hasShift`, `hasCtrl` (Cmd on macOS), `hasAlt`.
- `KeyEvent`: `key` (GLFW code; map names via `keyCode("space")`, `"enter"`,
  `"tab"`, `"escape"`, `"left"`, `"f1"`, letters, digits), `scancode`,
  `action`, `mods`, `keyName`, `press`, `release`, `repeat`, `held`,
  `consumed`. Keyboard events go to the focused panel/component after a
  press/toggle; text events go to the focused panel/component.
- `TextEvent`: `codepoint`, `text` (UTF-8), `consumed`.

### Transaction and error safety

Panel interactions run inside Rack history transactions: each press/drag/
release/click callback group is committed only if callbacks succeed; an
error or timeout aborts the transaction, rolling back mutations made during
that callback. Panel value changes are recorded as `PanelValueAction` history
entries (undoable via `rack_undo` / Cmd+Z). Callback timeouts disable panel
callbacks; repeated errors (3 errors) also disable callbacks for that
instance. Errors are reported in the Script panel console and via
`Subpatch.panelError` / `rack_get_panel.error`.

## Persistence

In the patch, a group stores:

- `panelSource` (AngelScript source) and `panelName` (display/filename),
- `panelHp` (stored width, 1..128; script `p.hp` determines built width),
- `panelValues` (map of macro/component names → 0..1 value),
- `panelDesign` (optional compact JSON design model when edited in the
  WYSIWYG Panel Designer; generated `panelSource` stays synchronized).

On load/rebuild, source is recompiled, components/macros recreated, persisted
values restored and applied to bound parameters. Scripts are unprivileged
(no `rack.savePatch`/script file writes). Invalid panel scripts do not corrupt
the rest of the patch; the panel reports an error and the group falls back to
the plain proxy.

## Debugging

- Script panel console shows `[panel <group name>] <error>` lines; Rack log
  has the same warning.
- `rack.subpatch(id).panelError`, `hasPanel`, `panelHp`, `panelName`. The
  document snapshot (`rack_get_patch` / `rack://patch`) lists subpatches with
  `hasPanel`, `panelHp`, `panelName`, `panelError` when a panel is attached.
- MCP: `rack_get_panel({subpatchId})` returns metadata, source, values, build
  state (`built`, `hp`, `activeView`, `error`); `rack_set_panel_value` / `rack_get_panel_value`;
  `rack_reload_panels` after editing source. WYSIWYG:
  `rack_get_panel_design({target:"panel", subpatchId})` returns `hasDesign`,
  `design`, `source`, `synced`, `built`, `designerActive`, `error`;
  `rack_get_panel_design` / `rack_set_panel_design` and the `rack_design_*`
  tools edit the design model; `rack_set_panel_view` switches pages.
- Common build failures:
  - `Panel must specify its HP width with p.hp = N (1..128)` — set `p.hp`.
  - `addKnob() can only be called from buildPanel` — add components only in
    `buildPanel`.
  - `Duplicate component name` / `Duplicate macro name` — use unique names.
  - `Component name must be 1..64 characters` — shorten custom names.
  - Script timeout in `buildPanel` — keep build lightweight; move work to
    callbacks or `onTick` in a regular script.
- After changing panel source inline through MCP, call `rack_reload_panels`
  or re-run `rack_set_panel` (which schedules a rebuild on the next UI step).
- WYSIWYG panels: `synced:false` means `panelSource` was edited outside the
  designer; the next design edit regenerates and overwrites it (the designer
  warns). Invalid design operations fail with an error and keep the previous
  stored design; `built:false` exposes the generated script build error. See
  [`panel-designer.md`](panel-designer.md).
