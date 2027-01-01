# Example synth patches

Ready-to-play Rack patches modeled on classic polysynths/monosynths. Each
patch embeds an AngelScript **root presentation** (`buildPanel`) and has
`openOnLoad: true` in its `presentation` JSON, so loading it opens directly in
presentation mode (toggle with **F5** / `Exit (F5)`; the
`Open in presentation mode` checkbox in the top-right toolbar controls the
saved flag).

| Patch | Model | Modules / cables | Presentation | Required plugins |
| --- | --- | --- | --- | --- |
| `model-d.vcv` | Minimoog Model D | 22 / 38 | `minimoog_panel.as` | Core, Fundamental, MockbaModular |
| `juno-106.vcv` | Roland Juno-106 | 29 / 39 | `juno106_panel.as` | Core, Fundamental, Atomic, Bogaudio, MUS-X, Venom, VultModulesFree |
| `oberheim-obx.vcv` | Oberheim OB-X | 40 / 53 | `obx_panel.as` | Core, Fundamental, Atomic, Bogaudio, MUS-X, Venom, VultModulesFree |

## Opening

- **Rack UI**: File → Open (`Cmd/Ctrl+O`) and pick a `.vcv` file.
- **MCP**: `rack_load_patch({"path": "/absolute/path/to/examples/oberheim-obx.vcv"})`
  (a running instance with the required plugins installed is needed; loading a
  different patch resets history).
- To edit the underlying module graph, press **F5** to leave presentation
  mode. The floating toolbar offers `Console` (split view with the Script
  panel), `Edit` (Panel Designer when the presentation has a design model, or
  the Script editor for script-authored panels such as these), and `Exit`.
- To save the auto-open behavior per patch, check `Open in presentation mode`
  before saving (or use `rack_set_presentation_open_on_load` over MCP); the
  flag is stored as `presentation.openOnLoad` in the patch file.

## Oberheim OB-X controls: SPREAD and VINTAGE

The OB-X example panel adds two toggle switches in the CONTROL block (the
patch modules sit in the expansion row at `y = 39140`):

- **SPREAD** — alternates each note/voice left/right in stereo, like vintage
  stereo polysynths. A polyphonic `Bogaudio POLYCON16` supplies alternating
  `-5 V / +5 V` pan CV per voice to a polyphonic `Bogaudio PAN` after the VCA.
  The left/right panned sums feed both channels of Audio 2 with equal-power
  compensation (`0.25 * sqrt(2)`); when off, Panning is centered (dual mono
  as before), when on voices alternate hard left/right (MIDI poly allocation
  uses Rotate by default).
- **VINTAGE** — applies voice-component modeling inspired by
  [voicecomponentmodeling.com/vcm.aspx](https://www.voicecomponentmodeling.com/vcm.aspx):
  stable per-voice lookup tables (8 voices, stored in the patch) for OSC 1
  fine tuning (`-5.0..+7.2` cents, most voices near 0, one or two pulled
  sharper/flatter), OSC 2 fine tuning (`-6.4..+4.8` cents), and VCF cutoff
  (`-0.050..+0.072 V`, 1 V/oct cutoff CV), plus per-voice ADSR time/sustain
  variance via the MUS-X ADSR polyphonic random scaling (15% when enabled).
  The lookup tables are gated into the existing pitch/cutoff CV sums through
  `CVMix` levels, so toggling VINTAGE off restores the unmodified OB-X
  signal path.

Both switches are off by default and are ordinary presentation controls with
real bindings (`spread` → `Panning 1`, `vintage` → three CVMix levels and both
ADSR random-scaling parameters); their state is saved in the patch.

The OB-X presentation layout is fully responsive and shares one vertical grid
across all six blocks: the same top header baseline, two common label/knob
rows (`gRow1LabelY`/`gRow1KnobY` and `gRow2LabelY`/`gRow2KnobY`), shared
button/switch rows (`gBtnTop`, `gModRow2Top`, `gSwitchTop`) and one section
title baseline. Labels, knob centers, switch cells and the envelope label
bands therefore line up horizontally from block to block as the surface
scales. The panel also includes a screen-printed background layer
(`drawBackgroundSilkscreen`): chassis legends and waveform glyphs on the top
band, manufacturer/model fine print and registration marks, inner block frames
and corner ticks, plus printed signal-flow and low-pass response diagrams in
the clear lower areas of the OSCILLATORS and FILTER blocks. All geometry,
fonts, diagrams and paddings are derived from the surface size; the layout
stays intact without overlaps at 1681×1125, 1229×694, 1000×560, 800×480 and
640×480.

The Juno-106 presentation follows the original hardware composition and
graphic theme: a left Roland brand panel with white logo and panel seam, the
red header band over LFO/DCO/HPF/VCF/VCA/ENV/CHORUS, the blue header band over
the JUNO-106 logo panel, a neutral charcoal panel finish, and a compact printed
nameplate rail. Its interactive controls are only real patch controls: a
3-position DCO range selector (16'/8'/4' cream keys with red LEDs), side-by-side
PULSE/SAW waveform keys with printed waveform symbols and LEDs, a 3-key
OFF/I/II chorus selector (I+II by latching both I and II, matching the original
buttons), vertical PWM MODE / POLARITY / MODE / PORTA switches, cream faders in
recessed slots, and black fluted VOLUME/PORTAMENTO knobs with ivory pointers and
0/10 scale ticks. No decorative non-functional buttons are drawn. All controls
share one grid (`gCtrlMidY`, `gRightCtlTop`/`gRightLabelY`/`gRightCtlMidY`),
labels adapt at narrow widths (`PWM MODE` wraps, `POLARITY` shortens to `POL`),
and geometry scales from available component height without overlaps at
1681×1125, 1000×528, 800×480 and 640×480.
All three example patches pre-render their static panel artwork (backdrop,
chassis/wood grain, printed labels and logos) into an offscreen `CanvasImage`
with `p.createImage("panelBg", p.width, p.height, "drawPanelBackdrop")` when
the surface fits the 4096 px / 4 Mpx per-image limit, cache the `CanvasImage@`
handle in `gPanelBg`, and only blit that cached texture from `onPanelDraw`;
each frame redraws only the dynamic knobs/switches. Theme-independent
`rgba(...)` color strings used by the hot callbacks are formatted once into
globals during `buildPanel` (`initCachedColors`) instead of allocating per
frame. The static layer renders once per panel build/resize
(`image.renderCount` stays at 1 across frames) and is automatically rebuilt at
the new size by the presentation resize rebuild. Larger surfaces (e.g. 4K
logical canvases above the cache limit) or a failed cached framebuffer fall
back to direct `drawPanelBackdrop` drawing instead of failing `buildPanel`.
All three patch presentations also
precompute unit `Path` objects in `buildPanel` and reuse them each frame for
the expensive per-knob knurling ridges, brushed-metal grain chords and live
pointer overlays (translated/scaled/rotated via Canvas transform and submitted
in one `strokePath`/`fillPath` call), avoiding dozens of individual `line()`
backend calls per knob. Every standard knob additionally caches its static
base (barrel, cap, grain, ticks and label) in a per-component `CanvasImage`
sprite whose callback resolves `p.component(c.imageName)`; each frame blits
that cached texture and redraws only the pointer/hover overlay. Tracked
labels use `Canvas.textSpaced`/`textWidthSpaced` (one call with cached widths
instead of per-character loops). The bundled `custom_panel.as` and
`presentation.as` examples use the same backdrop cache for their
theme-independent static scope background/grid, cache the `CanvasImage@`
handle and fixed `rgba()` constants, keep `themeColor()` chrome dynamic so
Appearance changes apply immediately, fall back to direct card drawing if the
cached image is null/invalid, and submit their dynamic waveform as one batched
`Path` via `strokePath` (flat `array<double>` + `addPolyline`); scope mode
labels are rebuilt only when the mode/key changes. See
`docs/agent/performance.md` for measured before/after
`Panel.drawMs` results (OB-X 4.32 → 0.94 ms, Model-D 3.93 → 1.61 ms,
Juno-106 1.76 → 1.24 ms).

The `.vcv` files are standard Rack `tar.zstd` archives containing
`patch.json` and an empty `modules/` directory; the presentation source is
embedded in `patch.json` so no external script files are required.
