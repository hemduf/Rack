---
name: rack-scripting
description: "Write, run and debug in-process AngelScript against a live VCV Rack 2.6.6 Document: modules/models/params/ports/cables, subpatches, virtual ports, script library, custom panels, root presentation mode and the WYSIWYG panel designer, using the complete API reference. Defaults panel/presentation rendering to optimized practices: CanvasImage static caches and component sprites, batched reusable Paths, textSpaced and Panel.drawMs benchmarks. Use when the user asks what a Rack script API can do, wants AngelScript examples, needs to automate a patch, attach an onTick script, inspect the API manifest, draw/optimize custom UI, or debug script errors/timeouts/rollback."
---

# Rack AngelScript scripting

Rack embeds **AngelScript 2.39 in-process** (UI thread only, one runtime per
`Document`). Scripts act on the live `Document` through a validated handle
API and run inside Rack history transactions — errors and timeouts roll back
mutations.

## References to load first

- **Complete API reference (713 entries, 23 categories)**:
  [`docs/agent/scripting-api.md`](../../docs/agent/scripting-api.md) — every
  function, method, signature and description from the live manifest.
  Repository root: `/Users/fabrizioduhem/Code/Rack`.
- Machine-readable manifest (if a tool/agent needs to query it):
  [`docs/agent/scripting-api.json`](../../docs/agent/scripting-api.json).
- From a running Rack over MCP: resource `rack://api`, tool
  `rack_list_script_api` (`query`, `category`, `limit`), resource
  `rack://scripts` for the library/examples, and `rack_run_script`.
- Console built-in help: `help()` or `help("query")`.
- Examples: [`res/tools/examples/`](../../res/tools/examples/) —
  `hello.as`, `inspect_patch.as`, `build_voice.as`, `on_tick.as`,
  `custom_panel.as`, `presentation.as`, `views_demo.as`, `tools_catalog.as`,
  `audio_monitor.as`.
- Custom UI scripts: see the `rack-custom-panels` skill,
  [`docs/agent/custom-panels.md`](../../docs/agent/custom-panels.md),
  [`docs/agent/performance.md`](../../docs/agent/performance.md) (rendering
  best practices, `Panel.drawMs`/`CanvasImage` metrics, measured results),
  [`docs/agent/presentation.md`](../../docs/agent/presentation.md) (root patch
  presentation mode: `rack.setPresentation`, `rack.presentationActive`,
  `Panel.isPresentation`, `p.width`/`p.height`) and
  [`docs/agent/panel-designer.md`](../../docs/agent/panel-designer.md)
  (WYSIWYG design JSON, macros/bindings/views, generated panels:
  `rack.getPanelDesign`, `rack.setPanelDesign`, `rack.openPanelDesigner`,
  `rack.closePanelDesigner`, `rack.designerActive`,
  `rack.setPresentationView`, `rack.setPanelView`, views getters and
  `Rack.createPanelDesign` / `Rack.designOp`).
- Real-time audio analysis: `rack.audio.source(...)` → `AudioSource.snapshot()`
  returns immutable waveform, levels, LUFS (momentary/short-term/integrated),
  FFT spectrum, spectrogram and stereo snapshots; see
  [`docs/agent/audio-analysis.md`](../../docs/agent/audio-analysis.md). Audio
  monitor components are available via `p.addAudioView(...)`, and MCP clients
  can use `rack_list_audio_sources`, `rack_audio_source` and
  `rack_audio_snapshot` directly.

## Runtime model and limits

- Timeouts: console/editor/script runs **1500 ms**; `onTick` event runs
  **80 ms**; MCP `rack_run_script` configurable **50–10000 ms** (default 1500).
- Memory **64 MB** per runtime, stack **128 KB**, max **20000 API calls** per
  run, nested API calls **32**.
- Console snippets can be bare statements or define `void main()` /
  `void onLoad()`. Script files run `main()` if present, else `onLoad()`.
- Attached patch scripts may define `void onTick()` (enable the script and
  Autorun in the Script panel; `onTick` runs per UI frame with the 80 ms
  budget).
- **Privileges**: console runs are privileged; attached scripts, custom panel
  scripts and MCP `rack_run_script` are unprivileged by default. Unprivileged
  runs cannot call `rack.savePatch` or script-library write/remove/rename/
  copyExample/attach/detach; use explicit MCP tools/console or
  `privileged:true` on `rack_run_script` for those.
- Each run is transactional: if compilation/runtime fails or times out, the
  transaction is aborted and document mutations from that run are rolled
  back. Panel callbacks are transactional per interaction (see
  `rack-custom-panels`).
- Values are handle types (`Module`, `Param`, `Port`, `Cable`, `Subpatch`,
  `VirtualPort`, `ModelInfo`, `ScriptInfo`, `Panel`, `Component`, `Macro`,
  `CanvasImage`, `Path`, `Canvas`, events). Handles with an `exists()` method can
  detect removed objects; invalid handles raise a script error when used.
- AngelScript property syntax maps to `get_`/`set_` methods: e.g.
  `m.fullName`, `p.name`, `w.value`, `e.press`, `w.pressed`.

## Core API map

**Monadic module groups**: `Module.monadIsLinked()`, `monadId()`, `monadName()`,
`monadSetName(name)`, `monadMemberCount()`, `monadSharedParams()`,
`monadSetParamShared()`, `monadSetSyncOutputs()`, `monadCreate()`, `monadJoin(id)`,
`monadUnlink()`; `Rack.createMonad()`, `createMonadFromSelection()`,
`createMonadFromModules(ids)`, `renameMonad(moduleId, name)`, `joinMonad()`,
`unlinkMonad()`, `listMonadGroups(query)`, `monadInfo(moduleId)`.

**Global facade**: `rack` (`Rack`), `scripts` (`Scripts`), `state`
(persistent dictionary shared across runs in the session), `help`, `print`/
`println`/`warn`/`error`, `assert`, `rgba(r,g,b,a)`, `themeColor(name)`,
`keyCode("name")`, `hasShift`/`hasCtrl`/`hasAlt`, plus AngelScript string/
math add-ons (`format`, `formatInt`, `parseInt`, `parseFloat`, `join`,
`sin`, `cos`, `clamp`-less math functions listed in the reference).

**Rack** (`rack.`): `models()`, `findModels(query)`,
`addModule(query)`, `addModuleAt(query,x,y)`, `addModuleIn(query,subpatchId)`,
`addModulePlugin(plugin,slug)`, `modules()`, `findModules(query)`,
`module(id)`, `cables()`, `subpatches()`, `subpatch(id)`, `group(ids,name)`,
`groupSelection(name)`, `select(m|ids)`, `selectAll()`, `deselectAll()`,
`selected()`, `selectedModules()`, `selectedSubpatches()`, `selectedSubpatchIds()`, `viewMode`/`set_viewMode(mode)`, `focusSubpatch(id)`,
`focusRoot()`, `fitView()`, `patchPath`, `dirty`, `moduleCount`,
`cableCount`, `savePatch([path])` (privileged), `connect(outPort,inPort)`.
UI/navigation & screenshots: `get_interface()` / `currentInterface`,
`interfaces()`, `navigate(target, tab="", view="", page=-1, subpatchId=0, designerTarget="")`,
`setInterface(target)`, `nextInterface()`, `prevInterface()` (targets:
`rack`, `nodal`, `split`, `presentation`, `presentation-split`, `designer`,
`browser`, `script`, `settings`, `tips`; `next`/`prev` cycle; optional tab,
presentation view, settings page, designer subpatch/designerTarget),
`screenshot([path])` (Rack window PNG only as base64; saving `path` requires
privileged runs; navigation and screenshots are refused inside panel
callbacks; `designer` on a script-authored panel falls back to the Script
editor).
View state: `focusSubpatchId` property (`get_focusSubpatchId()`),
`reloadPanels()`, `reloadPresentation()`. Presentation/design:
`hasPresentation`, `presentationName`, `presentationActive`,
`presentationError`, `getPresentationOpenOnLoad()`,
`setPresentationOpenOnLoad(bool)`, `setPresentation(name)`,
`setPresentationSource(name, source)`, `clearPresentation()`,
`setPresentationValue(name, value)`, `getPresentationValue(name)`,
`setPresentationView(name)`, `getPresentationView()`, `presentationViews()`,
`setPanelView(subpatchId, name)`, `getPanelView(subpatchId)`,
`panelViews(subpatchId)`, `getPanelDesign(presentation=true, subpatchId=0)`
(returns design JSON string), `setPanelDesign(presentation, subpatchId,
designJson)` (validates/regenerates unprivileged panel source; no
`rack.savePatch`), `createPanelDesign(presentation=true, subpatchId=0,
name="")`, `designOp(presentation, subpatchId, op, argsJson="")` (return result
JSON strings), `openPanelDesigner`, `closePanelDesigner`,
`get_designerActive`. Panel scripts add `Panel.addView`/`setView`/
`renameView`/`removeView`/`moveView`/`duplicateView`/`view`/`viewCount`/
`viewAt`/`hasView` and `Component.view`/`viewTarget`.

**Module**: ids/names (`id`, `plugin`, `brand`, `slug`, `name`, `fullName`,
`subpatchId`, `subpatchName`, `bypassed`, `x`, `y`, `hasNodalPos`, `nodalX`,
`nodalY`), counts, `param(name|index)`, `setParam`, `getParam`, `params()`,
`input`, `output`, `inputs()`, `outputs()`, `setBypassed`, `setPos`,
`setNodalPos`, `remove()`, `select()`, `exists()`.

**Param**: `moduleId`, `id`, `name`, `label`, `displayValue`, `unit`,
`description`, `value` (raw), `scaledValue` (0..1), `min`, `max`, `default`,
`exists()`, `reset()`.

**Port**: `moduleId`, `id`, `isInput`, `isOutput`, `name`, `fullName`,
`connected`, `voltage`, `channels`, `connect(other)`, `disconnect()`,
`cables()`. **Cable**: `id`, `outputModuleId`, `inputModuleId`, `outputId`,
`inputId`, `color`, `outputModule`, `inputModule`, `outputPort`, `inputPort`,
`remove()`.

**Subpatch**: `id`, `name`, `parent`, `color`, `collapsed`, `moduleCount`,
`childCount`, `hasPanel`, `panelHp`, `panelName`, `panelError`, `get_panelView`,
`panelViews()`, `setPanelView(name)`, `setPanel`, `setPanelSource`,
`clearPanel`, `setPanelHp`, `setMacro`, `getMacro`, `rename`, `setColor`,
`setCollapsed`, `focus`, `ungroup`, `modules()`, `children()`,
`virtualPorts()`, `moveModule(m)`.

**VirtualPort**: `id`, `subpatchId`, `name`, `isInput`, `targetCount`,
`rename`, `remove`, `addTarget(port)`, `removeTarget(port)`.

**Scripts** (`scripts.`): `list()`, `examples()`, `favorites()`, `recent()`,
`read(name)`, `readExample(name)`, `write`/`remove`/`rename`/`copyExample`/
`duplicate`/`writeNew`/`importTool`/`setMetadata`/`setFavorite`/`attach`/
`detach`/`syncAttached` (privileged where they write files/attach),
`metadataJson()`, `saveAttachedAsTool(name, newName="")`. `ScriptInfo`:
`name`, `description`, `tags`, `builtin`, `autorun`, `enabled`, `favorite`,
`inPatch`, `patchEnabled`, `patchAutorun`, `sourceDiffers`, `hasOnTick`,
`tickErrorCount`, `lastError`, `modified`. Tools live in `<Rack>/tools`
(examples in `res/tools/examples`); see the `rack-tools` skill. Running/using
a Tool from a script transaction is not supported (nested run); use the Tools
manager, View → Command Palette (`Ctrl/Cmd+Shift+P`), `:run`, or MCP
`rack_run_tool`/`rack_use_tool`.

**ModelInfo**: `plugin`, `brand`, `slug`, `name`, `fullName`, `description`,
`tags`, `hidden`, `create()`, `createAt(x,y)`.

## Common patterns

Inspect the patch:

```angelscript
void main() {
    println("Patch: " + rack.moduleCount + " modules, " + rack.cableCount + " cables");
    for (uint i = 0; i < rack.modules().length(); i++) {
        auto m = rack.modules()[i];
        println("  #" + m.id + " " + m.fullName + " [" + m.subpatchName + "]");
        for (uint p = 0; p < m.paramCount; p++) {
            auto param = m.param(p);
            println("      " + param.name + " = " + param.displayValue);
        }
    }
}
```

Find and build (note: array handles returned by APIs should be stored in a
local variable before indexing, as in the examples):

```angelscript
void main() {
    auto models = rack.findModels("tag:oscillator");
    for (uint i = 0; i < models.length() && i < 5; i++)
        println(models[i].plugin + ":" + models[i].slug + " — " + models[i].fullName);

    auto vco = rack.addModule("Fundamental:VCO-1");
    auto out = rack.addModule("Core:AudioInterface2");
    auto outs = vco.outputs();
    auto ins = out.inputs();
    rack.connect(outs[0], ins[0]);
    vco.param("Frequency").scaledValue = 0.5;   // or vco.setParam("Frequency", 0.5)
}
```

Subpatch with virtual port and panel:

```angelscript
void main() {
    auto ids = rack.selected();
    auto group = rack.group(ids, "Voice");
    group.setColor("#4f8cff");
    auto ports = group.virtualPorts();
    // create via UI/MCP or attach panel source:
    group.setPanel("custom_panel.as");
    group.setCollapsed(true);
}
```

State persistence and events:

```angelscript
// Session state survives runs in the same Rack session
void main() {
    int64 count = 0;
    state.get("counter", count);
    count++;
    state.set("counter", count);
    println("run #" + count);
}
```

```angelscript
// Attached patch script with onTick (enable + Autorun)
int ticks = 0;
void onTick() {
    ticks++;
    if (ticks % 120 == 0)
        println("onTick: " + ticks);
}
```

Always verify exact signatures against `scripting-api.md` / `rack://api`;
the manifest is the source of truth. Do not invent methods: every entry in
the manifest has a signature and a description (713 entries, including
operators).

## Panel rendering defaults (performance by default)

Every script that draws a custom panel/presentation must follow the
`rack-custom-panels` **Default rendering recipe** instead of drawing all
artwork from scratch each frame:

- **Static artwork in `CanvasImage`**: in `buildPanel`, create a full-panel
  `p.createImage("panelBg", p.width, p.height, "drawPanelBackdrop")` when
  `p.width <= 4096 && p.height <= 4096 && p.width*p.height <= 4194304`, plus a
  per-component base sprite named after each expensive repeated component
  (`p.createImage(w.name, w.width, w.height, "drawKnobBase")`, shared callback
  resolves `p.component(c.imageName)`). Blit with `c.drawImage(...)`; return
  only after checking `bg.valid`/`base.valid`, otherwise draw the direct
  fallback. Theme-dependent chrome stays dynamic or calls `image.invalidate()`.
- **Repeated geometry in `Path`s**: precompute unit/fixed paths once in
  `buildPanel` (`Path()`) or reuse via `reset()` + `addPolyline`/`addLines` on
  preallocated flat `array<double>` buffers; submit once per paint with
  `strokePath`/`fillPath`/`drawPath` (transform unit paths instead of
  recomputing segments; compensate stroke width `w / scale`). Never write
  per-segment `line`/`moveTo`/`lineTo` loops for ridges, grids, grain or
  waveforms.
- **Text**: use `c.textWidthSpaced`/`c.textSpaced` (one call) instead of
  per-character `textWidth`/`text` loops; bake static labels into the backdrop
  or sprites and keep live values in one text call.
- **Draw-safe code**: no allocations, string building or heavy loops in draw
  callbacks; cache handles/arrays/materials; never trigger a nested dirty image
  render inside an image callback.
- **Measure**: `Panel.drawMs` is the last completed panel draw; static images
  must show `renderCount == 1` and rising `blitCount` after warmup. Use
  `image.lastRenderMs` and compare `Panel.drawMs` before/after with the
  accumulator in `docs/agent/custom-panels.md`.

Reference implementations: `res/tools/examples/custom_panel.as`,
`presentation.as`, and the embedded presentations in `examples/*.vcv`
(backdrop cache, per-knob sprites, Path batches, `textSpaced`; OB-X
`Panel.drawMs` 4.32 → ~1.0 ms).

## Running and debugging

- **Console (Scripting panel)**: type snippets or `:run <script>`; `:limits`
  shows limits; `:mcp` controls the MCP server; `:patch info|save|load`. Tools
  (My Tools/Examples/In This Patch, metadata, favorites, attached-script
  toggles, sync) live in the Tools manager (`Ctrl/Cmd+Shift+T` / `:tools`) and
  the Command Palette (**View → Command Palette…**, `Ctrl/Cmd+Shift+P`); see
  the `rack-tools` skill.
- **MCP**: `rack_run_script({source, filename?, mode:"console"|"script",
  privileged?, timeoutMs?})` returns `{ok, output, error}`;
  `rack_list_script_api` searches the manifest; `rack_list_tools` /
  `rack_run_tool` / `rack_use_tool` / `rack_write_script` / `rack_read_script` /
  `rack_write_new_tool` / `rack_duplicate_tool` / `rack_import_tool` /
  `rack_set_tool_metadata` / `rack_sync_attached_script` /
  `rack_save_attached_as_tool` manage tools; `rack_editor_state` /
  `rack_editor_apply_edit` / `rack_editor_save` read, edit and save/apply the
  active editor buffer; `rack_editor_debug` drives the interactive debugger
  (`start` with breakpoints, `continue`, `stepOver`, `stepInto`, `stepOut`,
  `stop`, `state`) and returns paused line, call stack, locals and output;
  `rack_attach_script` / `rack_update_attached_script` / `rack_detach_script`
  manage attached scripts (enabling validates/runs once). Audio analysis is
  also available directly through `rack_list_audio_sources`,
  `rack_audio_source` and `rack_audio_snapshot`.
- Error output includes compilation/runtime messages; on failure the run
  rolled back — re-read the patch before retrying. Common causes: wrong
  handle type, calling a mutating method on an already-removed module, using
  a method with the wrong name, exceeding time/API-call limits, or calling a
  privileged method (`rack.savePatch`, `scripts.write`) from an unprivileged
  run.
- Keep loops/onTick work small: 80 ms budget, 20000 API calls, 64 MB memory.
  Cache arrays and handles in locals; avoid calling RPC-heavy getters in
  tight loops where possible.
- For batch changes that must succeed atomically, do them in one script run:
  either all mutations commit, or on any error/timeout the transaction
  aborts and everything rolls back. For multi-step agent workflows where the
  user wants partial progress, split into small calls and verify each step.
