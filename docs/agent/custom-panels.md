# Custom group panels (AngelScript UI)

A group/subpatch can render a scripted **custom front panel** in the Eurorack
view when it is collapsed to its proxy. Panels are AngelScript modules built
in-process by the same runtime as the scripting API: they declare components,
macros and parameter bindings in `buildPanel(Panel@ p)`, optionally draw with
the low-level NanoVG `Canvas` API, and receive mouse/keyboard/text events.
Panel source is stored in the patch, so panels travel with a `.vcv`/Rack patch.

Reference examples: [`res/tools/examples/custom_panel.as`](../../res/tools/examples/custom_panel.as)
and [`res/tools/examples/views_demo.as`](../../res/tools/examples/views_demo.as) (multi-view panel).
Full API manifest: [`scripting-api.md`](scripting-api.md) (`Panel`, `Component`,
`Macro`, `CanvasImage`, `Path`, `Canvas`, `MouseEvent`, `KeyEvent`, `TextEvent`).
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
  reflects/sets the active build view. Manage the view list during
  `buildPanel` with `p.renameView(old, new)`, `p.removeView(name)` (last view
  cannot be removed), `p.moveView(name, index)` and `p.duplicateView(name,
  newName)` (clones components with unique names and returns the new name).
  At runtime only the active view is drawn/hit-tested/focused;
  `Component.viewTarget = "ViewName"` switches after a built-in click (after
  `onClick`). Runtime switch: `p.setView(name)` / `Subpatch.setPanelView(name)`
  / `rack.setPanelView(subpatchId, name)` / MCP
  `rack_set_panel_view({target:"panel", subpatchId, name})`. Inspect with
  `p.view`, `p.viewCount`, `p.viewAt(i)`, `p.hasView(name)`,
  `Subpatch.get_panelView()` / `Subpatch.panelViews()`,
  `rack.getPanelView(id)` / `rack.panelViews(id)`, or MCP `rack_get_panel`
  (`activeView`, `views`, `viewCount`). Panels without views (and components
  with empty `view`) behave as before. See `res/tools/examples/views_demo.as`.
- Limits: 256 components, 64 macros, 64 offscreen images, 32 bindings per
  component/macro, 256 KB panel source (`kMaxPanelSource`), names 1..64 chars,
  labels up to 256 chars. Adding components or offscreen images outside
  `buildPanel` returns `NULL` and reports a script error.
- Components and macros are named. Components added with `addKnob` etc. get
  auto names (`knob1`, `slider1`, …) unless created via `addCustom(name, …)`;
  names are unique per panel and are used for persistence and
  `Subpatch.getMacro`/`setMacro` access.

## Components

All `Panel.add*` methods return a `Component@` handle (or `NULL` on error).
`Panel@`, `Component@`, `Macro@`, `CanvasImage@`, `Path@` and `Canvas@`
handles are refcounted: handles kept in globals, script objects or the shared
`state` dictionary stay valid (the object is retained) even after a panel
reload; a stale panel/image loses its runtime links (`manager = NULL`,
framebuffer released, canvas invalidated) so methods fail safely instead of
dangling. `Canvas` methods only draw while inside their draw callback; a
saved `Canvas@` handle no-ops once the callback returns. `MouseEvent@`,
`KeyEvent@` and `TextEvent@` remain valid only for the duration of their
callback.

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
- Images: `drawImage(image, x, y, w = -1, h = -1, alpha = 1.0, fit = "stretch")`
  and `drawImage(name, ...)` draw a cached `CanvasImage` (see below). `w`/`h`
  ≤ 0 use the image's natural size (one omitted dimension preserves aspect);
  `fit` is `stretch`, `contain` or `cover`; output is clipped to the target
  rect. `drawImageRegion(image, sx, sy, sw, sh, x, y, w, h, alpha = 1.0)`
  draws a source sub-rectangle into a target rectangle, enabling sprite
  atlases and scripted tiled caches.
- Paths: `beginPath`, `moveTo`, `lineTo`, `quadTo`, `cubicTo`, `arc`,
  `closePath`, `fill`, `stroke`; or replay a reusable `Path` object in one
  call with `fillPath(path, color = "")`, `strokePath(path, color = "",
  width = 0.0)` or `drawPath(path, fillColor = "", strokeColor = "", width =
  0.0)` (see below).
- Text: `setTextAlign(h, v)` (`0/1/2` = left/center/right, top/middle/bottom),
  `setFontWeight(weight)` (>= 600 semibold), `text(text, x, y, size, color, align = -1)`,
  `textWidth`, `textHeight`; `textSpaced(text, x, y, size, spacing, color =
  "", align = -1)` and `textWidthSpaced(text, size, spacing)` draw/measure
  tracked text in a single NanoVG call with cached widths (preferred over
  per-character `text()`/`textWidth()` loops).
- Icons: `icon(name, x, y, size, color)` draws a bundled Lucide icon (e.g.
  `"scan"`, `"settings"`, `"play"`), tinted with the color.
- Colors: `#RGB`, `#RRGGBB`, `#RRGGBBAA`, basic names or `"transparent"`;
  helpers `rgba(r, g, b, a)` and `themeColor("bg"|"panel"|"panelAlt"|
  "header"|"controlBg"|"controlHover"|"border"|"borderStrong"|"separator"|
  "text"|"muted"|"accent"|"accentText"|"accentSoft"|"danger"|"grid")`.
  Empty color arguments use the current paint/theme defaults.
- Drawing callbacks are time-limited (10 ms panel draw, 12 ms component
  draw, 12 ms offscreen image draw) and errors are recorded; drawing state is
  reset between callbacks. Avoid heavy loops in draw callbacks; prefer simple
  geometry or pre-render static layers into a `CanvasImage` cache.

## Offscreen images and render cache

Static backgrounds, grids, labels, logos and other layers that do not change
every frame can be rendered once into an offscreen hardware framebuffer and
then blitted as a single textured rectangle. The cache uses the same shared
NanoVG context (`Window::vg` / `Window::fbVg`) in standalone and VST3, so it
works for both group panels and root presentations. Panels are UI-thread only,
like the rest of the runtime.

```angelscript
void buildPanel(Panel@ p) {
    p.hp = 24;
    p.background = "#0b0e14";
    // Rendered lazily on the first draw, then reused until invalidated.
    // Guard full-surface caches against the 4096 px / 4 Mpx per-image limit.
    if (p.width <= 4096.0 && p.height <= 4096.0 && p.width * p.height <= 4194304.0)
        p.createImage("panelBg", p.width, p.height, "drawPanelBackground");
    p.createImage("scopeBg", 200, 80, "drawScopeBackground");
    Component@ scope = p.addCustom("scope", 10, 10, 200, 80);
    scope.onDraw = "drawScope";
    p.onDraw = "drawPanel";
}

void drawPanelBackground(Panel@ p, Canvas@ c) {
    // Expensive static artwork: gradients, grain, labels, logos...
    c.fillRoundRect(0, 0, c.width, c.height, 6, "#161922");
    c.text("STATIC LAYER", 12, 18, 11, "#f0f0f0", 0);
}

void drawScopeBackground(Panel@ p, Canvas@ c) {
    c.fillRoundRect(0, 0, c.width, c.height, 5, "#10131a");
}

void drawPanel(Panel@ p, Canvas@ c) {
    // First frame renders drawPanelBackground into a framebuffer; later frames
    // only sample the cached texture. Fall back to direct drawing above limits.
    CanvasImage@ bg = p.image("panelBg");
    bool cached = false;
    if (bg !is null) {
        c.drawImage(bg, 0, 0, c.width, c.height);
        cached = bg.valid;
    }
    if (!cached)
        drawPanelBackground(p, c);
    c.fillCircle(40, 40, 6, themeColor("accent")); // dynamic layer
}

void drawScope(Panel@ p, Canvas@ c, Component@ w) {
    // Inside component draw callbacks too; name overload also works.
    c.drawImage("scopeBg", 0, 0, w.width, w.height, 0.9, "contain");
    // ...draw dynamic waveform only...
}
```

> Keep `themeColor(...)`-dependent border/text/icon drawing in the dynamic
> callback (or call `image.invalidate()` when the relevant theme color changes)
> so Appearance changes apply immediately. The bundled examples cache only
> theme-independent backgrounds/grids.

- **Create** during `buildPanel`: `CanvasImage@ p.createImage(name, width,
  height, drawCallback = "")` (also `p.image(name)`, `p.imageAt(i)`,
  `p.imageCount`). Names are unique 1..64 chars and sizes are logical pixels.
  Limits: **64** images per panel, max **4096** px per side, **4 Mpx** logical
  per image and **6 Mpx** logical combined per panel. The framebuffer is
  allocated lazily on the first draw; its resolution follows
  `Window::pixelRatio` (auto, scales 1–3×) and is capped at **8 Mpx** physical
  per image. The image is re-rendered automatically when the panel rebuilds
  (including presentation resize), the pixel ratio changes or the window
  render context is recreated.
- **Draw callback**: `void drawCallback(Panel@ p, Canvas@ c)` or
  `void drawCallback(Canvas@ c)` uses the same `Canvas` API and local
  coordinates `0..width`/`0..height`. It runs with a 12 ms timeout only when
  lazy rendering is needed. Errors/timeouts count toward the panel error
  budget and latch that image as invalid; `invalidate()` clears the image latch
  only while the panel callbacks remain enabled. A timeout or three panel
  errors disable **all** callbacks until the panel is reloaded, so a disabled
  panel requires a reload even after `invalidate()`.
  A layer callback may sample already-cached images, but it must **not** start
  a nested dirty render (dirty layers are skipped/deferred; self-draws are
  ignored) because there is a single shared offscreen NanoVG context. Nested
  callback state (`panel`/`canvas` globals, line counters, timeout state) is
  saved/restored, and a nested render cannot extend the enclosing callback's
  deadline.
- **Invalidate**: assign `image.onDraw = "otherCallback"`, set
  `image.dirty = true`, or call `image.invalidate()` when the inputs of the
  cached drawing change (data, theme, etc.). The next draw re-renders into the
  same framebuffer; only one render happens per dirty change. Setting
  `image.dirty = false` cancels a pending refresh.
- **Component sprites**: `c.imageName` exposes the name of the image whose
  callback is running. A component callback can lazy-create/use a base image
  named after the component (`p.createImage(w.name, w.width, w.height,
  "drawKnobBase")`) whose callback looks up `p.component(c.imageName)` to draw
  the static label/body/ticks once, then blit it and draw only the live
  pointer/hover/value overlay each frame. The three example synth patches use
  this for every standard knob (knurled barrel, brushed cap, ticks, label) and
  fall back to direct drawing if `base.valid` is false. Call
  `image.invalidate()` if a cached component's static label/size changes.
- **Inspect**: `image.width`, `image.height`, `image.name`, `image.valid`
  (texture rendered), `image.dirty`, `image.renderCount` (successful
  framebuffer renders, including an empty-callback clear), `image.blitCount`
  (cache samples), and `image.lastRenderMs` (duration of the last offscreen
  render). `image.resize(width, height)` changes logical dimensions
  (validated against image/panel limits), invalidates and recreates the
  framebuffer on the next draw.
- **Display**: `c.drawImage(image, x, y, w = -1, h = -1, alpha = 1.0, fit =
  "stretch")` or `c.drawImage("name", ...)`. The callback is rendered
  on-demand before sampling when dirty. `alpha` is clamped to 0..1 and `fit`
  is `stretch`, `contain` or `cover`; the image is clipped to the target rect.
- **Lifecycle**: framebuffers are owned by the panel instance and deleted on
  panel reload, source change, `Panel.clear`, document shutdown and window
  context destruction; a non-reused context generation token prevents stale
  framebuffers from being reused/deleted after a VST3 editor close/reopen.
  Stale `CanvasImage@` handles remain safe (no-op). If OpenGL framebuffer
  creation fails, drawing is skipped and a warning is logged; the rest of the
  panel continues to render. On window context changes the framebuffer is
  released/recreated on the next draw.

## Path objects and batched geometry

`Path` is a refcounted, reusable NanoVG path geometry object with no GL
resources. Build it once or per frame, then submit the whole command list to
the C++ NanoVG backend in a single `Canvas.fillPath`, `strokePath` or
`drawPath` call instead of issuing one Canvas call per segment/line:

```angelscript
void drawExample(Panel@ p, Canvas@ c) {
    Path@ wave = Path();          // or: Path@ p; @p = Path();
    wave.moveTo(0, 40);
    wave.lineTo(100, 10);
    wave.quadTo(150, 40, 200, 10);
    wave.closePath();
    array<double> points = {0, 40, 50, 10, 100, 40, 150, 10, 200, 40};
    wave.addPolyline(points, false);          // one call for many points
    array<double> lines = {0, 70, 200, 70, 0, 78, 200, 78};
    wave.addLines(lines);                     // batched disjoint lines
    c.strokePath(wave, themeColor("accent"), 1.5);
    // Whole-path combined paint (one script call; fill then stroke):
    c.drawPath(wave, rgba(79, 140, 255, 55), "#4f8cff", 1.5);

    // Reuse without reallocating command storage:
    wave.reset();
    wave.addPolyline(points, true);
    c.fillPath(wave, "#224466");
}
```

- Factory/object: `Path@ p = Path()` (to reassign an existing handle use
  `@p = Path()`); `p.commandCount`, `p.empty`, `p.reset()`.
- Segment builders: `moveTo(x,y)`, `lineTo(x,y)`, `quadTo(cx,cy,x,y)`,
  `cubicTo(c1x,c1y,c2x,c2y,x,y)`, `arc(cx,cy,r,a0,a1,dir = 1)`, `closePath()`,
  `line(x1,y1,x2,y2)`, `rect(x,y,w,h)`, `roundRect(x,y,w,h,r)`,
  `circle(cx,cy,r)` (bounded polygon, cheap tessellation).
- Batch builders (one script→C++ call):
  - `addPolyline(array<double>@ points, bool closed = false)` — flat
    `x0,y0,x1,y1,...` coordinate pairs (at least two points; even length).
  - `addLines(array<double>@ points)` — flat `x1,y1,x2,y2` groups; appends
    disjoint line subpaths.
  - Coordinates must be finite; malformed/invalid arrays raise a script error
    without modifying the path.
- Rendering: `fillPath(path, color = "")`, `strokePath(path, color = "",
  width = 0.0)`, `drawPath(path, fillColor = "", strokeColor = "",
  width = 0.0)`. Empty color strings use the current Canvas fill/stroke paint
  (solid or gradient); width `<= 0` uses the Canvas current stroke width.
  Path coordinates use the Canvas current transform/clip/alpha state.
- Limits and safety: max **32768** commands per Path, max **4096** live Path
  objects and **1M** reserved command slots total in the process (vector
  capacity is accounted and retained until destruction); exceeding a limit
  raises a script error and leaves existing commands intact. Paths have no GL resources
  and are not tied to a panel instance; handles stored outside the panel module
  (e.g. in `state`) remain valid across panel reloads. They are UI-thread only
  and subject to the same callback timeouts/memory limits as other script
  objects.
- Examples: the bundled `custom_panel.as` and `presentation.as` examples reuse
  a `Path` and fill a flat `array<double>` each frame, then submit the whole
  waveform with one `strokePath` call instead of 50+ `moveTo/lineTo` Canvas
  calls. The three example synth patches (`examples/*.vcv`) precompute unit
  `Path` objects in `buildPanel` for knob knurling ridges, brushed-metal grain
  chords and dynamic pointer overlays, cache each standard knob's static base
  in a `CanvasImage` sprite, use `textSpaced` for tracked labels, and keep
  only pointers/hover/value changes live; their full-panel backdrops are
  cached in `CanvasImage` with a 4 Mpx / 4096 px guard and direct-draw
  fallback.

## Default rendering recipe (performance by default)

Use this recipe for **every** script-drawn panel or presentation. Direct
per-frame drawing of all artwork is only the fallback for surfaces beyond the
cache limits or after a framebuffer failure. The repository agent skills
(`rack-custom-panels`, `rack-scripting`, `rack-mcp`) require this recipe by
default.

### 1. Cache the static backdrop

During `buildPanel`, cache theme-independent static artwork (chassis, printed
labels, logos, gradients, static grids) when the surface fits the 4 Mpx /
4096 px limits. `onPanelDraw` blits it and returns only after confirming
`bg.valid`, so failed framebuffers and oversized surfaces still draw directly.

```angelscript
void buildPanel(Panel@ p) {
    // ... add components/macros ...
    if (p.width <= 4096.0 && p.height <= 4096.0 &&
        p.width * p.height <= 4194304.0)
        p.createImage("panelBg", p.width, p.height, "drawPanelBackdrop");
    p.onDraw = "drawPanel";
}

void drawPanelBackdrop(Panel@ p, Canvas@ c) {
    // Static artwork only; no live values, no themeColor().
}

void drawPanel(Panel@ p, Canvas@ c) {
    CanvasImage@ bg = p.image("panelBg");
    if (bg !is null) {
        c.drawImage(bg, 0, 0, c.width, c.height);
        if (bg.valid) return;
    }
    drawPanelBackdrop(p, c);
}
```

### 2. Cache per-component static bases as sprites

For expensive repeated components (custom-drawn knobs, buttons, faders), cache
the static base (body, cap, ticks, label, static gradients) in a `CanvasImage`
named after the component and blit it every frame; redraw only the live
pointer/hover/value overlay. The shared base callback resolves its component
through `c.imageName`.

```angelscript
// During buildPanel, when creating a component w:
p.createImage(w.name, w.width, w.height, "drawKnobBase");

void drawKnobBase(Panel@ p, Canvas@ c) {
    Component@ w = p.component(c.imageName);
    if (w is null) return;
    drawKnobStatic(p, c, w); // body, ticks, label, static gradients
}

void drawKnob(Panel@ p, Canvas@ c, Component@ w) {
    CanvasImage@ base = p.image(w.name);
    if (base !is null) {
        c.drawImage(base, 0, 0, c.width, c.height);
        if (base.valid) {
            drawKnobOverlay(c, w); // pointer, hover, live value only
            return;
        }
    }
    drawKnobStatic(p, c, w);
    drawKnobOverlay(c, w);
}
```

Limits: **64** images per panel, **4096 px** per side, **4 Mpx** logical/image,
**6 Mpx** logical/panel, **8 Mpx** physical/image (DPR auto scale ≤ 3×).
Prioritize repeated heavy components; use a shared atlas with
`Canvas.drawImageRegion` when the 64-image budget is tight.

### 3. Batch repeated geometry with reusable `Path` objects

Precompute unit/fixed geometry once in `buildPanel` (knurl ridges, ticks,
brushed grain, pointer wedges) or reuse a dynamic `Path` with `reset()` +
`addPolyline`/`addLines` on a preallocated flat `array<double>`. Submit once
with `strokePath`/`fillPath`/`drawPath`, and transform unit paths instead of
recomputing all segments (compensate stroke width by `1 / scale`).

```angelscript
Path@ gRidges;
Path@ gWave;
array<double>@ gWavePoints;

void buildPanel(Panel@ p) {
    @gRidges = Path();
    for (int i = 0; i < 32; i++) {
        double a = 6.2831853 * double(i) / 32.0;
        gRidges.line(cos(a) * 0.8, sin(a) * 0.8, cos(a) * 0.99, sin(a) * 0.99);
    }
    @gWave = Path();
    @gWavePoints = array<double>(64 * 2);
}

void drawWave(Panel@ p, Canvas@ c, Component@ w) {
    // Fill gWavePoints (x0,y0,x1,y1,...) from live data.
    gWave.reset();
    gWave.addPolyline(gWavePoints, false);
    c.strokePath(gWave, "#36c98f", 1.5);
}

void drawRidgeRing(Canvas@ c, double cx, double cy, double R) {
    c.save();
    c.translate(cx, cy);
    c.scale(R, R);
    c.strokePath(gRidges, rgba(0, 0, 0, 200), 1.0 / R);
    c.restore();
}
```

Do not write per-segment `Canvas.line`/`moveTo`/`lineTo` loops when one `Path`
call can submit the geometry.

### 4. Text, paint and callback rules

- Use `c.textWidthSpaced(...)` and `c.textSpaced(...)` for tracked labels —
  one backend call with cached widths instead of per-character `textWidth`/
  `text` loops. Bake static labels into the backdrop/component sprites; format
  live values directly in one text call.
- Bake static gradients and shapes into cache images; keep per-frame overlays
  to solid paints where possible.
- Keep `themeColor(...)`-dependent chrome dynamic or call
  `image.invalidate()` when the theme changes; cached artwork must not freeze
  theme colors.
- Avoid allocations, string building and heavy loops in draw callbacks; keep
  handles and arrays cached in locals/globals.
- Do not start a dirty nested image render inside an image callback; sample
  only already-cached images there.
- Always keep the direct-drawing fallback for surfaces beyond limits or when
  `image.valid` is false.

### 5. Measure and verify

Read `Panel.drawMs` (last completed panel draw), `image.lastRenderMs`,
`image.renderCount` and `image.blitCount`. After warmup, static caches should
have `renderCount == 1` and `blitCount` increasing every frame. Compare
`Panel.drawMs` averages before/after (see the accumulator and results below),
not FPS. If `renderCount` keeps rising, check invalidation/theme colors in
cached callbacks; if `drawMs` is high, check for per-segment loops,
per-character text, per-frame allocations or uncached artwork. Reference
optimized implementations: `res/tools/examples/custom_panel.as`,
`presentation.as` and the three `examples/*.vcv` synth presentations.

## Performance instrumentation and benchmarking

The runtime exposes durable per-frame metrics so scripts and MCP benchmarks
can measure rendering without temporary instrumentation:

- `Panel.drawMs`: duration in milliseconds of the last completed panel draw
  (all callbacks/components plus nested image renders; excludes buffer swap).
- `CanvasImage.lastRenderMs`, `image.renderCount`, `image.blitCount`: offscreen
  render cost and cache-hit counts.

Example benchmark accumulator inside a presentation script:

```angelscript
int gWarm = 0; int gFrames = 0; double gSum = 0.0;
void onPanelDraw(Panel@ p, Canvas@ c) {
    if (gWarm < 30) { gWarm++; return; }
    gSum += p.drawMs; // previous completed frame
    gFrames++;
    state["benchMs"] = gSum / double(gFrames);
    state["benchFrames"] = gFrames;
}
```

Benchmark results on the bundled OB-X presentation (1537×1024, 40 modules,
`Panel.drawMs` accumulated over 4 s after 30-frame warmup, two runs):
`old 68007d46` 4.32 ms → cache+Path `748921c6` 2.66 ms → current (cache +
component sprites + Path pointers + `textSpaced`) **1.00 ms** per panel draw
(about **−77 %**); Model-D 3.93 → 1.61 ms and Juno-106 1.76 → 1.24 ms. The
synthetic 4 000-line Path test went from 1.56 ms (`Canvas.line` loop) to
0.53 ms (`Path.addLines` + one `strokePath`, **−66 %**). See
[`performance.md`](performance.md) for methodology, caveats and remaining
optimization ideas (tiled 4K caches, atlas migration, button/fader sprites).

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
