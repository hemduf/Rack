---
name: rack-custom-panels
description: "Design, attach, optimize and debug custom AngelScript front panels for VCV Rack 2.6.6 groups/subpatches and root presentation interfaces: WYSIWYG Panel Designer (design JSON, macros, bindings, views/pages), buildPanel with required p.hp, knob/slider/button/toggle/label/LED/meter/display/custom components, parameter and macro bindings, low-level NanoVG Canvas drawing, offscreen CanvasImage render cache (pre-render static layers and per-component sprites), reusable Path objects with batched arrays submitted in one fill/stroke call, textSpaced, Panel.drawMs benchmarking, mouse/key/text/wheel events, persistence and undo. Defaults to optimized rendering: cache full backdrop and component bases, batch repeated geometry in Paths, avoid per-character text loops. Use when the user asks for a custom panel on a group, a scripted module/group UI, panel widgets/macros, visual panel editing/designer, views/pages, panel drawing with Canvas, improving/optimizing panel rendering performance, or when a panel fails to build or its callbacks misbehave."
---

# Rack custom group panels

A group (subpatch) can show a scripted panel on its **collapsed proxy** in the
Eurorack view. Panels are AngelScript modules built in-process against the
live `Document`, stored in the patch (`panelSource`, `panelName`, `panelHp`,
`panelValues`), and driven by the same runtime as normal scripts.

## References

- Full guide: [`docs/agent/custom-panels.md`](../../docs/agent/custom-panels.md)
  and WYSIWYG designer guide:
  [`docs/agent/panel-designer.md`](../../docs/agent/panel-designer.md)
  (repository root `/Users/fabrizioduhem/Code/Rack`).
- Complete API reference: [`docs/agent/scripting-api.md`](../../docs/agent/scripting-api.md)
  — sections `Panel`, `Component`, `Macro`, `CanvasImage`, `Path`, `Canvas`,
  `MouseEvent`, `KeyEvent`, `TextEvent`, plus global helpers `rgba`,
  `themeColor`, `keyCode`, `hasShift`/`hasCtrl`/`hasAlt`.
- Reference examples:
  [`res/tools/examples/custom_panel.as`](../../res/tools/examples/custom_panel.as)
  (12 HP group panel: macros, bindings, custom Canvas component,
  mouse/wheel/key/text),
  [`res/tools/examples/presentation.as`](../../res/tools/examples/presentation.as)
  (full-surface root patch presentation interface) and
  [`res/tools/examples/views_demo.as`](../../res/tools/examples/views_demo.as)
  (multi-view panel).
- Root presentation mode: [`docs/agent/presentation.md`](../../docs/agent/presentation.md)
  — same `buildPanel(Panel@ p)` with `p.isPresentation == true`, live
  `p.width`/`p.height` full window surface, no required `p.hp`, rebuild on
  resize; toggle with F5 / toolbar / menu / `rack.presentationActive` /
  `:presentation on|off`; attach via `:presentation use|set <name>`,
  `rack.setPresentation("presentation.as")` / `rack.setPresentationSource`,
  or MCP `rack_set_presentation`. A built presentation shows the top-right
  toolbar checkbox `Open in presentation mode`; its saved `openOnLoad` flag
  reopens presentation mode automatically when the patch loads (MCP
  `rack_set_presentation_open_on_load`, `rack_get_presentation.openOnLoad`).
- WYSIWYG Panel Designer: open with `F6` / presentation Edit pill / **View → Panel
  designer** / `:designer [presentation|<id>|close]` / presentation **Edit**
  pill / group right-click **Edit in panel designer** / AngelScript
  `rack.openPanelDesigner(presentation, subpatchId)` / MCP
  `rack_open_panel_designer`. Design model JSON is stored as `panelDesign`
  (group) or `presentation.design`; `Rack.getPanelDesign`/`setPanelDesign`,
  `Rack.createPanelDesign`/`designOp`, `Rack.setPresentationView`/`setPanelView`,
  `Rack.getPresentationView`/`presentationViews`/`getPanelView`/`panelViews`;
  views: `p.addView(name)`, `p.setView(name)`, `p.renameView(old, new)`,
  `p.removeView(name)`, `p.moveView(name, index)`, `p.duplicateView(name,
  newName)`, `Component.view`, `Component.viewTarget`; `Subpatch.panelViews`/
  `get_panelView`/`setPanelView`. Figma-like UI:
  Pages panel + Layers/Patch in the left sidebar, draggable floating
  component toolbar, grid/snap chips, layer reordering, drag & drop
  param/macro/view bindings, embedded images and KnobMan-style filmstrips
  (`p.addImage`/`p.addFilmstrip`, design version 2 assets), offscreen
  `CanvasImage` cache (`p.createImage`, `c.drawImage`) for static layers, blue selection
  tags, sectioned inspector, multi-selection (Shift/Cmd-click, marquee,
  Cmd/Ctrl+A) with union-box resize (Shift uniform) and resize guides,
  multi-property batch editing (value/color/background/opacity/visibility/
  flags with mixed states), editable multi W/H steppers, align/distribute/
  z-order toolbar, smart alignment guides and paired X/Y/W/H steppers, Edit
  menu/context menu with cut/copy/paste/paste in place/duplicate/delete/select
  all and a cross-page clipboard shared with the system clipboard and persisted
  across restarts (`designer-clipboard.json`). `Panel@`/
  `Component@`/`Macro@`/`CanvasImage@`/`Path@`/`Canvas@` handles are refcounted
  and stay valid across panel reloads (stale images lose their framebuffer and
  no-op safely; saved `Canvas@` handles only draw inside callbacks).
- MCP group panels: `rack_set_panel`, `rack_get_panel`, `rack_clear_panel`,
  `rack_set_panel_value`, `rack_get_panel_value`, `rack_set_panel_hp`,
  `rack_reload_panels`; presentation: `rack_get_presentation`,
  `rack_set_presentation`, `rack_clear_presentation`,
  `rack_set_presentation_value`, `rack_get_presentation_value`,
  `rack_set_presentation_active`, `rack_set_presentation_open_on_load`; designer:
  `rack_get_panel_design`,
  `rack_set_panel_design`, `rack_create_panel_design`,
  `rack_design_add_component`/`_update_component`/`_remove_component`,
  `rack_design_add_macro`/`_update_macro`/`_remove_macro`,
  `rack_design_add_binding`/`_update_binding`/`_remove_binding`,
  `rack_design_add_view`/`_rename_view`/`_remove_view`, `rack_design_update`,
  `rack_design_add_asset`/`_remove_asset`, `rack_design_move_layer`/
  `_move_component`/`_duplicate_component`/`_duplicate_view`/`_move_view`,
  `rack_design_add_audio_source`/`_update_audio_source`/`_remove_audio_source`,
  `rack_set_panel_view`, `rack_open_panel_designer`,
  `rack_close_panel_designer` (130 tools total; API manifest 713 entries);
  interfaces/screenshots: `rack_get_interface`, `rack_list_interfaces`,
  `rack_navigate`, `rack_screenshot` (Rack window only, never the OS desktop);
  resources `rack://api` and guide `rack://guide`. `rack_get_panel`,
  `rack_get_presentation` and `rack_get_panel_design` report `activeView`.

## Default rendering recipe (apply to every scripted panel)

Script-drawn panels and presentations **use static caching and batching by
default**; direct per-frame drawing is only the fallback when a surface
exceeds cache limits or a framebuffer fails. New/edited panel scripts that
draw substantial artwork without this recipe are not finished.

1. **Cache the full static backdrop** in `buildPanel` when the surface fits:
   `p.width <= 4096`, `p.height <= 4096`, `p.width * p.height <= 4194304`.

   ```angelscript
   // buildPanel: only when within the 4096 px / 4 Mpx limits
   if (p.width <= 4096.0 && p.height <= 4096.0 &&
       p.width * p.height <= 4194304.0)
       p.createImage("panelBg", p.width, p.height, "drawPanelBackdrop");
   ```

   `drawPanelBackdrop(Panel@ p, Canvas@ c)` draws only static artwork (chassis,
   labels, logos, gradients, static grid). The panel draw blits it and skips
   direct drawing **only if `bg.valid`** (so framebuffer failures fall back):

   ```angelscript
   void drawPanel(Panel@ p, Canvas@ c) {
       CanvasImage@ bg = p.image("panelBg");
       if (bg !is null) {
           c.drawImage(bg, 0, 0, c.width, c.height);
           if (bg.valid) return;
       }
       drawPanelBackdrop(p, c); // fallback beyond 4 Mpx / 4096 px or on failure
   }
   ```

2. **Cache per-component static bases in sprites.** In `buildPanel` (when
   adding each expensive repeated component, e.g. custom-drawn standard
   knobs/buttons/faders): `p.createImage(w.name, w.width, w.height,
   "drawKnobBase")`. A shared callback resolves the component with
   `Component@ w = p.component(c.imageName);`, draws label/ticks/body/gradient
   once, and the per-frame component callback blits `p.image(w.name)` then
   draws only the live pointer/hover/value overlay. Check `base.valid` and
   fall back to direct drawing on failure. Prioritize repeated heavy
   components and stay within **64 images/panel** (use a shared atlas with
   `drawImageRegion` when needed).

3. **Batch repeated geometry into reusable `Path` objects.** Create unit or
   fixed `Path`s once in `buildPanel` (`Path()`) for knurl ridges, ticks,
   grain, grid lines and pointer wedges. Each frame, fill a preallocated flat
   `array<double>` and call `path.reset()` + `path.addPolyline(...)`/
   `addLines(...)`, then submit once with `strokePath`/`fillPath`/`drawPath`.
   Transform unit paths with `save`/`translate`/`rotate`/`scale` and compensate
   stroke width (`w / scale`) instead of recomputing every segment. Do not
   loop per-segment `Canvas.line`/`moveTo`/`lineTo` when one `Path` call does
   the same work.

4. **Use single-call tracked text** — `c.textWidthSpaced(text, size, spacing)`
   and `c.textSpaced(text, x, y, size, spacing, color, align)` — never
   per-character `textWidth`/`text` loops. Bake static labels into the
   backdrop/component sprites; format live values directly in one text call.

5. **Keep dynamic state and theme correct.** `themeColor(...)`-dependent
   chrome must stay dynamic or be invalidated via `image.invalidate()` on
   theme change. Do not trigger a nested dirty image render inside an image
   callback (sample only already-cached images there). Avoid allocations and
   expensive loops in draw callbacks; use cached handles/arrays/locals.

6. **Verify and benchmark with built-in metrics.** Read `Panel.drawMs` (last
   completed panel draw), `image.lastRenderMs`, `renderCount` and `blitCount`.
   After warmup, static caches must have `renderCount == 1` and `blitCount`
   growing every frame; if `renderCount` keeps increasing, something is
   invalidating redraws. Compare `Panel.drawMs` before/after (not FPS); use the
   accumulator in `docs/agent/custom-panels.md` and see
   [`docs/agent/performance.md`](../../docs/agent/performance.md).

Limits: max **64** images/panel, **4096 px** per side, **4 Mpx** logical/image,
**6 Mpx** logical/panel, **8 Mpx** physical/image (auto DPR ≤ 3×), 12 ms
offscreen timeout. Guard dimensions before `createImage`; always keep a direct
drawing fallback so large surfaces and framebuffer failures still render.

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
  `Panel.add*`/`addMacro`/`addView`/`setView` are allowed inside it
  (`addKnob() can only be called from buildPanel`). Limits: 256 components,
  64 macros, 32 bindings per component/macro, 16 views, 256 KB source, names
  1..64 chars, labels ≤256 chars.
- **Views/pages**: `p.addView(name)` declares a view during build; `p.setView`
  activates a build or runtime view; components added while a view is active
  belong to it (`Component.view`). Manage views during build with
  `p.renameView(old, new)`, `p.removeView(name)` (one view remains minimum),
  `p.moveView(name, index)`, `p.duplicateView(name, newName)` (clones
  components with unique names). `Component.viewTarget = "Name"` switches view
  on built-in click after `onClick`. Runtime/inspection APIs:
  `p.view`/`viewCount`/`viewAt`/`hasView`/`setView`,
  `Subpatch.get_panelView()`/`panelViews()`/`setPanelView(name)`,
  `rack.getPanelView(id)`/`panelViews(id)`/`setPanelView(id, name)`,
  `rack.getPresentationView()`/`presentationViews()`/
  `rack.setPresentationView(name)`, MCP `rack_set_panel_view` and views in
  `rack_get_panel`/`rack_get_presentation`. See
  `res/tools/examples/views_demo.as`. Only active-view components draw/receive
  input; switching resets focus/hover/drag. Panels without views are
  unchanged.
- **WYSIWYG designer**: for visual editing use the Panel Designer instead of
  writing layout AngelScript — `rack_create_panel_design` (`target:"panel",
  subpatchId` for groups; default `presentation`), add components/macros/
  bindings/views with `rack_design_*` tools or the overlay (palette, live
  canvas preview, inspector tabs Component/Macros/Views, drag/resize, arrow
  nudge, Delete, `Cmd/Ctrl+Z`, `F5` preview, `F6` close). Design JSON
  (`version:2`, embedded `assets[]`, `hp`/`canvasWidth`/`canvasHeight`,
  `macros[]`, `views[]` with `components[]` and `bindings[]`) regenerates
  deterministic `buildPanel` source; `rack_get_panel_design` reports `hasDesign`, `design`, `source`,
  `synced`, `built`, `error`, `designerActive`. Updates preserve
  `panelValues`/matching names and are undoable. Existing script-authored
  panels without a design are never overwritten silently: opening the designer
  switches to the script editor on the panel source (Save/Run applies it
  back, undoable); `synced:false` means
  `panelSource` diverged — next design edit regenerates it (warning shown).
  Presentation designs scale their reference canvas uniformly to live
  `p.width`/`p.height`; group designs use `hp`. Full details:
  `docs/agent/panel-designer.md`.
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
`background`, `hovered`, `pressed`, `dragging`, `macro`, `view`,
`viewTarget`, `bindingCount`, and callbacks `onDraw`, `onMouse`, `onKey`,
`onText`, `onWheel`, `onClick`, `onChange`. Setting `w.value` propagates to
bindings/macros and is undoable; `visible=false` hides and disables
hit-testing; `enabled=false` keeps visible but ignores built-in input.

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

Apply the **default rendering recipe** above to every callback that draws;
the APIs below are the building blocks.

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
  `cubicTo`, `arc`, `closePath`, `fill`, `stroke`; batched `fillPath(path,
  color)` / `strokePath(path, color, width)` / `drawPath(path, fillColor,
  strokeColor, width)` replay a reusable `Path` in one backend call; text
  `setTextAlign`, `setFontWeight`, `text`, `textWidth`, `textHeight`,
  `textSpaced(text, x, y, size, spacing, color, align)` /
  `textWidthSpaced(text, size, spacing)` (single-call tracked text with cached
  widths); `icon(name, x, y, size, color)` for bundled Lucide icons (e.g.
  `"scan"`); images `drawImage(imageOrName, x, y, w = -1, h = -1, alpha = 1,
  fit = "stretch"|"contain"|"cover")` draws a cached offscreen `CanvasImage`;
  `drawImageRegion(image, sx, sy, sw, sh, x, y, w, h, alpha = 1)` blits a
  source sub-rectangle (sprite atlases / tiled caches). `c.imageName` is the
  name of the `CanvasImage` whose callback is running (empty outside image
  callbacks) — use it to look up `p.component(c.imageName)` in a shared base
  callback.
- `Path` objects (batch path geometry; no GL resources): create via
  `Path@ path = Path();` (reassign with `@path = Path()`), build with
  `moveTo`, `lineTo`, `quadTo`, `cubicTo`, `arc`, `closePath`, `line`, `rect`,
  `roundRect`, `circle`, or batch `addPolyline(array<double>@ xy, closed)` /
  `addLines(array<double>@ xy)` (flat coordinate arrays; one script→C++ call);
  inspect `commandCount`/`empty`; reuse with `reset()`. Submit once with
  `c.fillPath`/`c.strokePath`/`c.drawPath`; path coordinates use the current
  Canvas transform/clip/alpha and empty colors use current fill/stroke paint.
  Limits: 32768 commands/Path, 4096 live Paths, 1M reserved command slots
  total (retained vector capacity counts until destroy); invalid arrays/limits
  raise script errors without modifying existing commands.
- `CanvasImage` offscreen cache (pre-render static layers):
  `p.createImage(name, width, height, "drawCallback")` in `buildPanel`,
  `p.image(name)`/`p.imageAt(i)`/`p.imageCount`, `c.drawImage(...)`. The
  callback (`void drawCallback(Panel@ p, Canvas@ c)` or `(Canvas@ c)`) renders
  once into a hardware framebuffer, lazily on first draw and again only after
  `image.invalidate()` / `image.dirty = true` / `image.onDraw = ...` (or panel
  rebuild/resize/pixel-ratio/context change). Read `image.valid`,
  `image.dirty`, `image.renderCount` (successful framebuffer renders),
  `image.blitCount` (cache samples), `image.lastRenderMs` (last render cost);
  `image.resize(width, height)` resizes + invalidates (validated against
  limits). Guard full-surface layers: limits are 64 images, 4096 px side,
  4 Mpx logical/image, 6 Mpx logical/panel; auto DPR scale max 3×, 8 Mpx
  physical/image; 12 ms timeout. Check `p.width*p.height <= 4194304` and fall
  back to direct drawing above limits (bundled synth examples do), and check
  `bg.valid` after `drawImage` before skipping the direct fallback so
  framebuffer failures still draw. Do not trigger a nested dirty image render
  from inside an image callback (sample only already cached images); self/dirty
  nested draws are skipped. Keep `themeColor()`-dependent chrome dynamic or
  invalidate on theme change. Framebuffers are released on reload/destroy/
  context destruction by a generation token; errors latch that image, while
  any timeout or 3 errors disable all panel callbacks until reload (invalidate
  alone cannot recover a disabled panel). Static panel artwork goes in
  a guarded full-panel `p.createImage(...)` drawn first from `onPanelDraw` per
  the default rendering recipe above; cache
  per-component static bases (labels/ticks/knob body/gradients) in images
  named after the component (callback resolves `p.component(c.imageName)`),
  then blit and draw only the dynamic pointer/value/hover overlay each frame —
  bundled synth examples do this for all standard knobs. `Panel.drawMs`
  reports the last completed panel draw duration; `CanvasImage.lastRenderMs`
  reports offscreen render cost for benchmarking.
- Colors: `#RGB`, `#RRGGBB`, `#RRGGBBAA`, basic names, `"transparent"`;
  `rgba(255,255,255,18)`, `themeColor("accent"|"muted"|"border"|"text"|
  "panel"|"background"... )` per API reference.
- Limits/timeouts: draw panel 10 ms, draw component 12 ms, draw CanvasImage
  12 ms, input callbacks 30 ms. Timeout disables panel callbacks; 3 errors also
  disable callbacks for that instance (reload to recover). Avoid costly loops/
  allocations in draw; draw state resets between callbacks. Apply the default
  rendering recipe above: cache static layers and per-component bases in
  `CanvasImage` sprites, batch multi-segment vector geometry into `Path`
  objects (including transformed pointer overlays), and use `textSpaced`
  instead of per-character text loops; see `docs/agent/performance.md` for
  measured results and remaining ideas.

## Transactions, persistence and errors

- Each panel interaction runs in a Rack history transaction: press/drag/
  release/click callbacks commit only if all succeed; an error/timeout aborts
  and rolls back mutations made in that callback. Value changes create
  `PanelValueAction` history entries (undoable via Console/Cmd+Z/MCP
  `rack_undo`/`rack_redo`).
- Patch stores `panelSource`, `panelName`, `panelHp`, `panelValues`, and
  optional `panelDesign` (compact design JSON string for WYSIWYG panels;
  presentation uses `"presentation": {name, source, values, design?, openOnLoad}`); on
  load/rebuild the source recompiles, values restore and macros apply to their
  bindings. Build failure leaves the group usable with a plain proxy and
  reports the error; it does not corrupt the patch. Copy/paste and patch
  save/load preserve the design model and source; design updates are undoable
  snapshot actions (`update panel design` / `update presentation design`).
- Panels run unprivileged (no `rack.savePatch`, no script-file writes).
- Debug: Script panel console shows `[panel <group>] <error>`; use
  `rack.subpatch(id).panelError`, `hasPanel`, `panelHp`, `panelName`; MCP
  `rack_get_panel` returns `built`, `hp`, `error`, source and values. After
  editing source call `rack_reload_panels` (or re-run `rack_set_panel`).
  WYSIWYG: `rack_get_panel_design` returns `hasDesign`, `design`, `source`,
  `synced`, `built`, `designerActive`, `error`; designer UI shows validation
  errors in its bottom bar and keeps the last valid design; `synced:false`
  warns that `panelSource` was edited externally; `built:false` exposes the
  generated build error. Unknown view names make `rack_set_panel_view`/panel
  `setView` fail or return false.
- Common failures: missing/invalid `p.hp`; adding components outside
  `buildPanel`; duplicate component/macro names; empty/too-long names;
  syntax errors in callbacks; timeout in `buildPanel`/draw; binding to an
  unknown parameter/module (silently unresolved or error depending on call —
  verify with `rack_get_panel`/console).

Start from `res/tools/examples/custom_panel.as` for group panels or
`res/tools/examples/presentation.as` for the root presentation interface
rather than inventing a new layout; copy it via `rack_copy_example_script` or
paste its source into `rack_set_panel({subpatchId, source})` /
`rack_set_presentation({source})`, or in the console use `:presentation use`,
then inspect with `rack_get_panel` / `rack_get_presentation` and iterate.
