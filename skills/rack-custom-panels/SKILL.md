---
name: rack-custom-panels
description: "Design, attach and debug custom AngelScript front panels for VCV Rack 2.6.6 groups/subpatches: buildPanel with required p.hp, knob/slider/button/toggle/label/LED/meter/display/custom components, parameter and macro bindings, low-level NanoVG Canvas drawing, mouse/key/text/wheel events, persistence and undo. Use when the user asks for a custom panel on a group, a scripted module/group UI, panel widgets/macros, panel drawing with Canvas, or when a panel fails to build or its callbacks misbehave."
---

# Rack custom group panels

A group (subpatch) can show a scripted panel on its **collapsed proxy** in the
Eurorack view. Panels are AngelScript modules built in-process against the
live `Document`, stored in the patch (`panelSource`, `panelName`, `panelHp`,
`panelValues`), and driven by the same runtime as normal scripts.

## References

- Full guide: [`docs/agent/custom-panels.md`](../../docs/agent/custom-panels.md)
  (repository root `/Users/fabrizioduhem/Code/Rack`).
- Complete API reference: [`docs/agent/scripting-api.md`](../../docs/agent/scripting-api.md)
  — sections `Panel`, `Component`, `Macro`, `Canvas`, `MouseEvent`,
  `KeyEvent`, `TextEvent`, plus global helpers `rgba`, `themeColor`,
  `keyCode`, `hasShift`/`hasCtrl`/`hasAlt`.
- Reference examples:
  [`res/scripts/examples/custom_panel.as`](../../res/scripts/examples/custom_panel.as)
  (12 HP group panel: macros, bindings, custom Canvas component,
  mouse/wheel/key/text) and
  [`res/scripts/examples/presentation.as`](../../res/scripts/examples/presentation.as)
  (full-surface root patch presentation interface).
- Root presentation mode: [`docs/agent/presentation.md`](../../docs/agent/presentation.md)
  — same `buildPanel(Panel@ p)` with `p.isPresentation == true`, live
  `p.width`/`p.height` full window surface, no required `p.hp`, rebuild on
  resize; toggle with F5 / toolbar / menu / `rack.presentationActive` /
  `:presentation on|off`; attach via `:presentation use|set <name>`,
  `rack.setPresentation("presentation.as")` / `rack.setPresentationSource`,
  or MCP `rack_set_presentation`.
- MCP group panels: `rack_set_panel`, `rack_get_panel`, `rack_clear_panel`,
  `rack_set_panel_value`, `rack_get_panel_value`, `rack_set_panel_hp`,
  `rack_reload_panels`; presentation: `rack_get_presentation`,
  `rack_set_presentation`, `rack_clear_presentation`,
  `rack_set_presentation_value`, `rack_get_presentation_value`,
  `rack_set_presentation_active`; API manifest `rack://api` and guide
  `rack://guide`.

## Contract

For a **group panel** (default):

```angelscript
void buildPanel(Panel@ p) {
    p.hp = 12;                  // REQUIRED for group panels: 1..128 HP (12 HP = 180 px)
    p.title = "Mini Voice";     // optional
    p.background = "#1b1e26";   // optional theme override
    p.accent = "#4f8cff";       // optional accent
    // add components and macros here only
}

void main() { /* optional: runs when the script is executed from the library */ }
```

- `p.hp` **must** be set in `buildPanel` for **group panels** (`1..128`);
  otherwise the build fails (`Panel must specify its HP width with p.hp = N
  (1..128)`). For **root presentation panels** (`p.isPresentation == true`) do
  NOT set `p.hp`: use `p.width` and `p.height` (live full-surface size); the
  panel rebuilds on resize. Presentation bindings search all modules in the
  patch, not just one group. See `docs/agent/presentation.md`.
- Body coordinates: `p.width = hp * 15`, `p.height = 340` (3U minus the 40 px
  group header), origin top-left. Components use panel-local coordinates.
- `buildPanel` runs once per instance with a 500 ms timeout; only
  `Panel.add*`/`addMacro` are allowed inside it (`addKnob() can only be called
  from buildPanel`). Limits: 256 components, 64 macros, 32 bindings per
  component/macro, 256 KB source, names 1..64 chars, labels ≤256 chars.
- Attach via UI (right-click group → **Custom Panel**), console
  (`rack.subpatch(id).setPanel("custom_panel.as")` or
  `setPanelSource("panel.as", source)`), or MCP `rack_set_panel`.
  `setPanel("name.as")` resolves user scripts first, then bundled examples.
  `clearPanel()` removes the panel. Changing panel source clears saved
  `panelValues`.
- Panels display on the collapsed group; expanding the group still shows its
  modules. `Subpatch.setPanelHp` sets stored HP, but script `p.hp` wins at
  build.

## Components

`Panel.add*` returns a `Component@` (NULL on error). Kinds: `knob`, `slider`,
`button`, `toggle`, `label`, `led`, `meter`, `display`, `custom`.

| Call | Notes |
| --- | --- |
| `p.addKnob(label, x, y, radius = 14)` | `x,y` top-left of `2*radius` square; drag sets 0..1; double-click resets 0.5; Shift fine-tunes drag |
| `p.addSlider(label, x, y, w, h, horizontal = false)` | vertical by default; drag 0..1; double-click reset 0.5 |
| `p.addButton(label, x, y, w, h)` | momentary (value 1 while pressed); use `onClick` |
| `p.addToggle(label, x, y, w, h)` | flips value 0/1; `onClick`/`onChange` |
| `p.addLabel(text, x, y, size = 10, color = "")` | size 4..128 |
| `p.addLed(label, x, y, radius = 5, color = "")` | radius 2..100; `value` 0..1 intensity |
| `p.addMeter(label, x, y, w, h, color = "")` | level bar from `value` 0..1 |
| `p.addDisplay(label, x, y, w, h)` | value box |
| `p.addCustom(name, x, y, w, h)` | script-drawn/controlled (onDraw/onMouse/onWheel/onKey/onText) |

Properties (property syntax accesses `get_`/`set_`): `name`, `label`, `kind`,
`x`, `y`, `width`, `height`, `value`, `visible`, `enabled`, `color`,
`background`, `hovered`, `pressed`, `dragging`, `macro`, `bindingCount`, and
callbacks `onDraw`, `onMouse`, `onKey`, `onText`, `onWheel`, `onClick`,
`onChange`. Setting `w.value` propagates to bindings/macros and is undoable;
`visible=false` hides and disables hit-testing; `enabled=false` keeps visible
but ignores built-in input.

### Parameter and macro bindings

```angelscript
Macro@ tone = p.addMacro("Tone", 0.5);
tone.onChange = "onToneChange";
tone.bind("VCO-1", "Frequency", 0.0, 1.0);   // scaled 0..1 parameter range
tone.bindId(moduleId, "Pulse Width", 0.2, 0.8);
tone.bind("plugin:slug", "Cutoff");            // module query forms

Component@ knob = p.addKnob("Tone", 8, 14, 14);
knob.bindMacro(tone);                          // mirrors/drives macro
knob.bindParam("Level");                       // first module in group exposing param
knob.bind("VCO-1", "Frequency");               // direct parameter binding
```

- Bindings map component/macro 0..1 to parameter **scaled** range `min..max`;
  up to 32 bindings per component/macro; `clearBindings()` removes them.
- Module selectors: full name, model name, slug, `plugin:slug`, or numeric id;
  parameter selector: name, label or integer index.
- Component without macro and with direct binding reflects the parameter value
  each frame (when not dragging/pressed). Macro restore applies bound
  parameters without pushing history. Values persist in `panelValues`.
- External control: `Subpatch.setMacro(name, value)` / `getMacro(name)`, MCP
  `rack_set_panel_value` / `rack_get_panel_value`, or component `onClick`.
- `onChange` runs for user/script value changes (including macro
  propagation); `onClick` runs for button/toggle clicks. Keep callbacks
  lightweight and avoid feedback loops.

## Drawing and events

Panel callbacks (override names via `p.onDraw`, `p.onMouse`, `p.onKey`,
`p.onText`; defaults optional):

```angelscript
void onPanelDraw(Panel@ p, Canvas@ c) {}
bool onPanelMouse(Panel@ p, MouseEvent@ e) { return false; }
bool onPanelKey(Panel@ p, KeyEvent@ e) { return false; }
bool onPanelText(Panel@ p, TextEvent@ e) { return false; }
```

Component callbacks:

```angelscript
void drawScope(Panel@ p, Canvas@ c, Component@ w) {}        // w.onDraw = "drawScope"
bool onScopeMouse(Panel@ p, Component@ w, MouseEvent@ e) {} // w.onMouse
bool onScopeWheel(Panel@ p, Component@ w, MouseEvent@ e) {} // w.onWheel
bool onScopeKey(Panel@ p, Component@ w, KeyEvent@ e) {}     // w.onKey
bool onScopeText(Panel@ p, Component@ w, TextEvent@ e) {}   // w.onText
void onReset(Panel@ p, Component@ w) {}                     // w.onClick (value arg optional)
void onLevelChange(Panel@ p, Component@ w, double value) {} // w.onChange
void onToneChange(Panel@ p, double value) {}                // macro.onChange
```

- Dispatch: component `onMouse` first; if it returns true (or sets
  `e.consumed = true`) built-in interaction is skipped. Then built-in drag/
  click handling for knobs/sliders/buttons/toggles. If unhandled, panel
  `onMouse`. Returns true / `e.consumed` stops propagation.
- `MouseEvent`: `x`, `y` (component-local in component callbacks, panel-local
  otherwise), `panelX`, `panelY`, `dx`, `dy`, `scrollX`, `scrollY`, `button`
  (0 left, 1 right, 2 middle), `action`, `mods`, `press`, `release`, `move`,
  `dragging`, `wheel`, `doubleClick`, `consumed`; helpers `hasShift`,
  `hasCtrl` (Cmd on macOS), `hasAlt`.
- `KeyEvent`: `key` (GLFW code via `keyCode("space")`, `"enter"`, `"tab"`,
  `"escape"`, `"left"`, `"f1"`, letters/digits), `scancode`, `action`, `mods`,
  `keyName`, `press`, `release`, `repeat`, `held`, `consumed`. Focus follows
  the last pressed panel/component; text events deliver UTF-8 via
  `TextEvent.text` and `codepoint`.
- `Canvas` (local coords, `c.width`/`c.height`): state `save`/`restore` (max
  16 nested)/`reset`, `translate`, `rotate`, `scale`, `alpha`, `clipRect`;
  paint `setFill`, `setStroke`, `setStrokeWidth`, `setLineCap`,
  `setLineJoin`, linear/radial fill/stroke gradients; shapes `fillRect`,
  `strokeRect`, `fillRoundRect`, `strokeRoundRect`, `fillCircle`,
  `strokeCircle`, `line`; paths `beginPath`, `moveTo`, `lineTo`, `quadTo`,
  `cubicTo`, `arc`, `closePath`, `fill`, `stroke`; text `setTextAlign`,
  `setFontWeight`, `text`, `textWidth`, `textHeight`; `icon(name, x, y, size,
  color)` for bundled Lucide icons (e.g. `"scan"`).
- Colors: `#RGB`, `#RRGGBB`, `#RRGGBBAA`, basic names, `"transparent"`;
  `rgba(255,255,255,18)`, `themeColor("accent"|"muted"|"border"|"text"|
  "panel"|"background"... )` per API reference.
- Limits/timeouts: draw panel 10 ms, draw component 12 ms, input callbacks
  30 ms. Timeout disables panel callbacks; 3 errors also disable callbacks for
  that instance. Avoid costly loops/allocations in draw; draw state resets
  between callbacks.

## Transactions, persistence and errors

- Each panel interaction runs in a Rack history transaction: press/drag/
  release/click callbacks commit only if all succeed; an error/timeout aborts
  and rolls back mutations made in that callback. Value changes create
  `PanelValueAction` history entries (undoable via Console/Cmd+Z/MCP
  `rack_undo`/`rack_redo`).
- Patch stores `panelSource`, `panelName`, `panelHp`, `panelValues`; on
  load/rebuild the source recompiles, values restore and macros apply to their
  bindings. Build failure leaves the group usable with a plain proxy and
  reports the error; it does not corrupt the patch.
- Panels run unprivileged (no `rack.savePatch`, no script-file writes).
- Debug: Script panel console shows `[panel <group>] <error>`; use
  `rack.subpatch(id).panelError`, `hasPanel`, `panelHp`, `panelName`; MCP
  `rack_get_panel` returns `built`, `hp`, `error`, source and values. After
  editing source call `rack_reload_panels` (or re-run `rack_set_panel`).
- Common failures: missing/invalid `p.hp`; adding components outside
  `buildPanel`; duplicate component/macro names; empty/too-long names;
  syntax errors in callbacks; timeout in `buildPanel`/draw; binding to an
  unknown parameter/module (silently unresolved or error depending on call —
  verify with `rack_get_panel`/console).

Start from `res/scripts/examples/custom_panel.as` for group panels or
`res/scripts/examples/presentation.as` for the root presentation interface
rather than inventing a new layout; copy it via `rack_copy_example_script` or
paste its source into `rack_set_panel({subpatchId, source})` /
`rack_set_presentation({source})`, or in the console use `:presentation use`,
then inspect with `rack_get_panel` / `rack_get_presentation` and iterate.
