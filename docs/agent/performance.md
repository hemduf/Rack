# Panel rendering performance

Durable metrics, benchmark method and optimization status for scripted panels
and the bundled example synths.

## Instrumentation (built-in)

- `Panel.drawMs` — milliseconds spent in the last completed panel draw in
  `Manager::Impl::drawPanel`: root `onPanelDraw`, every component callback,
  `CanvasImage` lazy renders and blits. Excludes `glfwSwapBuffers`/vsync.
  Read it in a panel callback to record the previous frame in `state` (see
  `custom-panels.md`) or poll it from a benchmark script.
- `CanvasImage.lastRenderMs` — offscreen framebuffer render duration.
- `CanvasImage.renderCount` / `blitCount` — cache miss renders vs cached blits.

These replace temporary `Window::step` instrumentation and stay available in
normal builds (no environment flag).

## Method

- Standalone Rack 2.6.6 macOS ARM64 build from this repository.
- Presentation surface 1537×1024 (or per-example current window), same OB-X
  patch modules/cables, presentation scripts swapped in-memory over MCP.
- Each scenario: 30-frame warmup (first-frame offscreen renders excluded),
  then `Panel.drawMs` averaged over 4 s (or 3 s for all-example sweep), two
  cycles; values below are means of cycles.
- Scenarios:
  - `old 68007d46`: original OB-X presentation (no cache, no Path, per-segment
    Canvas calls, per-character tracked text).
  - `748921c6`: full-panel `CanvasImage` backdrop + batched dark knurl `Path`
    (previous commit).
  - current: adds per-component static knob base sprites (`CanvasImage`),
    pointer overlay `Path`s, and `textSpaced`/`textWidthSpaced` tracked text.

## Results

### OB-X (same 40-module patch, presentation source variants)

| Scenario | `Panel.drawMs` / frame | Delta vs old |
| --- | ---: | ---: |
| `old 68007d46` | 4.32 ms | — |
| `748921c6` (cache + Path) | 2.66 ms | −38 % |
| current (cache + Path + knob sprites + spaced text) | **1.00 ms** | **−77 %** |
| current, cache disabled | 2.63 ms | −39 % |
| current, knob base sprites disabled | 2.23 ms | −48 % |
| current, cache + sprites disabled | 3.87 ms | −10 % |

- Cache effect (sprites on): 2.63 → 1.00 ms (**−62 %**).
- Knob-sprite effect (cache on): 2.23 → 1.00 ms (**−55 %**).
- Current OB-X caches 21 `CanvasImage`s (backdrop + 20 standard knobs); each
  component base renders once (`renderCount = 1`, e.g. 0.17 ms) and is blitted
  every frame (`blitCount` grows ~28/s) while only the pointer/hover overlay
  is redrawn.
- Synthetic Path benchmark (4 000 diagonal lines in one panel callback):
  legacy `Canvas.line()` loop 1.56 ms → `Path.addLines()` + one `strokePath`
  **0.53 ms** (**−66 %**).

### All three example patches (old `68007d46` → current)

| Patch | Old | Current | Delta |
| --- | ---: | ---: | ---: |
| `model-d.vcv` | 3.93 ms | **1.61 ms** | −59 % |
| `juno-106.vcv` | 1.76 ms | **1.24 ms** | −30 % |
| `oberheim-obx.vcv` | 4.32 ms | **0.94 ms** | −78 % |

Note: `Panel.drawMs` measures panel rendering work, not total frame time;
FPS in the test environment is paced by swap/vsync and the Rack shell/audio
engine, so compare `drawMs` rather than FPS. Timings are CPU/GPU dependent and
should be re-measured on the target machine; the built-in metrics make that a
single script change.

## Optimization tracks status

Implemented:

1. **Static component sprites** — `Canvas.imageName` enables callbacks to look
   up their component (`p.component(c.imageName)`); examples cache standard
   knob bases and blit + dynamic pointer overlay. Image limit raised 16 → 64
   (still 4 Mpx/image, 6 Mpx/panel, 8 Mpx physical/image, DPR ≤ 2×).
2. **Path batching** — precomputed unit `Path`s for knurl ridges/grain,
   dynamic pointer triangles/wedges via transformed `Path`, waveform batches
   (`addPolyline`/`addLines`), single `strokePath`/`fillPath`/`drawPath`.
3. **Text cost** — `Canvas.textSpaced` / `textWidthSpaced` use NanoVG letter
   spacing in one call (cached widths) and replace per-character tracked text
   loops in the synth presentations.
4. **Gradients/paint** — static gradients, labels and bodies are baked into
   component sprites/backdrop; per-frame overlays use solid paint mostly.
5. **Resize/atlas primitives** — `CanvasImage.resize(w,h)` (validated,
   recreated lazily), `Canvas.drawImageRegion(src subrect → target)` for
   atlases/tiles; large full-surface caches guard 4 Mpx and fall back direct.
   Full automatic tiling remains available to scripts via multiple
   `CanvasImage`s + `drawImageRegion`.
6. **Durable instrumentation** — `Panel.drawMs`, `CanvasImage.lastRenderMs`,
   `renderCount`, `blitCount`.

Remaining ideas: cache button/fader/switch bases too (examples currently cache
standard knobs; knobs dominate), migrate per-component images into a shared
atlas via `drawImageRegion`, and add an optional tiled 4K backdrop helper.
