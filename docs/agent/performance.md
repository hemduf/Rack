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

## Default best practices (required by the agent skills)

The repository skills (`rack-custom-panels`, `rack-scripting`, `rack-mcp`)
point to the canonical recipe in
[`custom-panels.md`](custom-panels.md#default-rendering-recipe-performance-by-default)
and require it by default for every script-drawn panel or presentation:

1. Cache static backdrop artwork in a guarded full-panel `CanvasImage`
   (`<= 4096 px` per side, `<= 4 Mpx`), blit it in `onPanelDraw`, and skip
   direct drawing only after `bg.valid` (direct fallback otherwise).
2. Cache per-component static bases in `CanvasImage` sprites named after the
   component (`p.component(c.imageName)` in a shared callback); blit the base
   and draw only live pointer/hover/value overlays.
3. Precompute unit/fixed `Path` geometry in `buildPanel`; reuse dynamic paths
   with `reset()` + `addPolyline`/`addLines` on preallocated flat arrays and
   submit one `strokePath`/`fillPath`/`drawPath` call (transform unit paths;
   compensate stroke width by `1 / scale`). No per-segment loops for ridges,
   grids, grain or waveforms.
4. Use `textSpaced`/`textWidthSpaced` instead of per-character text loops;
   bake static labels into images; keep `themeColor()` chrome dynamic or
   invalidate.
5. Avoid allocations/heavy loops in draw callbacks, never trigger a dirty
   nested image render inside an image callback, and keep the guarded direct
   fallback.
6. Verify with `Panel.drawMs`, `image.lastRenderMs`, `renderCount` (`== 1`
   after warmup for static caches) and `blitCount` (grows each frame); compare
   `Panel.drawMs` averages, not FPS.

The recipe is also encoded in `skills/rack-custom-panels/SKILL.md`,
`skills/rack-scripting/SKILL.md` and `skills/rack-mcp/SKILL.md`.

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
   (still 4 Mpx/image, 6 Mpx/panel, 8 Mpx physical/image, DPR ≤ 3×).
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


## Post-review optimization wave benchmarks (v2.1)

The performance review fixes (panel/step caches, direct script API facade, audio worker
gating/precomputed windows, editor incremental caches, designer transaction/caches,
MCP/streaming/browser preview work, VST3 real-time/editor work) were validated with:

- `make test` (code editor model tests) and `make bench-editor`: 25,001-line /
  200,000-token model benchmark improved LineCache.build 16.30 → 10.15 ms
  (−38 %), collectSymbols 29.05 → 19.88 ms (−32 %), format 15.88 → 12.88 ms
  (−19 %); find/replace stayed ~2 ms.
- MCP smoke test: 118 tools / 683 API entries / 23 categories, direct TCP and
  stdio bridge OK.
- Example patches load and render with cached sprites (`built:true`,
  `active:true`, `error:null`, backdrop `renderCount=1`).
- Audio analysis live test: waveform/levels/loudness/spectrum/spectrogram
  snapshots valid at 48 kHz, integrated reset works, release frees the slot.
- Designer create/add/update/undo and editor buffer open/apply/diagnostics
  smoke-tested live; VST3 `smoke_host` and `editor_smoke` pass.

`Panel.drawMs` remaining cost on the OB-X presentation in this environment is
dominated by per-frame button/switch cells (~1.5 ms of ~1.9 ms at 1728×998),
not by binding resolution, image cache lookups or script callback dispatch
(now cached/zero-copy).


### Follow-up completion (remaining review items)

- **Audio snapshots**: `AudioSnapshot` now stores immutable shared buffers
  (`AudioFloatBuffer`): spectrum uses copy-on-write shared buffers, spectrogram
  uses immutable per-column tiles (a new column allocates only `rows` floats,
  publishing shares tile pointers), waveform/stereo are owned shared buffers.
  Consumers use safe accessors; idle/config publishes avoid full vector copies.
- **Audio monitor UI**: spectrogram cells are batched by quantized heat color
  (at most 32 path/fill calls instead of up to 2304), stereometer points are one
  batched path; rows log-tilt frequencies are precomputed per draw.
- **Designer audio sources (M7)**: panel instances track designer-declared
  sources with shared references; panel-created sources are released on
  destroy/rebuild/failed build, so retarget/rename/removal no longer leaks slots
  or fails reloads.
- **Nodal previews**: `PreviewService` handles async cache loads, coalescing,
  1/frame cache-miss renders, bounded pending/ready queues and LRU buffers;
  NodalView requests/uploads at most 4/frame only for visible viewport nodes.
- **Theme/Settings**: `theme::palette()` and Settings row/label/choice/slider
  measurements are cached by theme generation + language/font/context revision.
- **Examples**: fixed `rgba()` colors and backdrop/scope `CanvasImage` handles
  are cached in the 3 `.vcv` presentations and both `.as` examples, with direct
  draw fallback; themeColor remains dynamic and archives were repacked intact.
- **Targeted history**: subpatch rename/color/collapse/pos/ports/targets,
  move/reparent, Nodal drags and presentation `openOnLoad` use compact
  field-level actions; full snapshots remain only for structural group/paste/
  ungroup/delete.
- **VST3**: editor render/input/state commit no longer holds globalUiMutex for
  whole frames (main-thread marshaling + per-instance locks), fallback fonts are
  lazy in plugin/embedded windows and font file bytes are shared process-wide,
  and `/tmp/Rack2` symlink updates are atomic/retained with O(1) plugin lookup.

Final validation after these changes: `make test`, `make bench-editor`
(LineCache.build 9.88 ms, collectSymbols 19.24 ms, format 12.83 ms), MCP smoke
(118 tools/683 entries), all 3 examples built/active, audio shared snapshot +
tile/reset/release test, Designer audio source add/retarget/rename/remove test,
targeted history rename/undo/redo and openOnLoad undo, Nodal view switch, and
VST3 `smoke_host` + `editor_smoke` all pass.
