# Multi-instance Rack VST3 — architecture proposal

Goal: several `Rack VST3` / `Rack VST3 Instrument` components in the same DAW
process must be independent in practice — audio, MIDI, automation, state,
editors, scripts/presentation and MCP — and should not take the DAW down or
leak third-party plugin state between instances.

Today the adapter is already **multi-instance aware inside one process**, but
it is not **multi-instance isolated**. This document audits what is shared,
lists the failure modes, compares options, and proposes a staged solution.

## 1. Current state audit

### Already per instance (works today)

`RackInstance` (`adapters/vst3/src/instance.h/.cpp`) owns:

- a `rack::Context` with its own `engine`, `scene`, `patch`, `history`,
  `event`, `midiLoopbackContext` and `Document` (including its script
  runtime and custom panels);
- a `VstAudioDevice` / `VstMidiDevice` registered in per-context maps
  (`audio_driver.cpp`, `midi_driver.cpp`);
- a `ParameterSurface` (1024 automation slots + 2080 hidden MIDI controller
  parameters);
- per-instance temp/autosave directories, editor size/zoom/scroll state and
  its `RKV3` v3 state blob (patch archive + slot mapping + view state);
- a private `processLock_` around processing/state/active transitions;
- an editor backend (`editor_mac.mm`) with its own OpenGL context and
  `Window::Backend`.

`rack::APP` is a `thread_local Context*` (`src/context.cpp`) and
`RackVst3Processor` guards every UI/audio entry point with `ContextGuard`.
`RackVST3Smoke` already creates a second component while the first one is
still alive, so the basic per-instance data model is sound.

### Process-global today (sources of conflict)

| Area | Where | Multi-instance effect |
| --- | --- | --- |
| Rack services / asset paths / settings / logger / translations / driver registries / UI theme | `Runtime::get()` (`runtime.cpp`), Rack globals | One copy per DAW process; settings changes, language, log destination and several caches affect every instance. |
| Plugin registry and module libraries | `plugin::plugins`, `plugin::loadPlugins`, background loader (`src/plugin.cpp`) | Libraries are loaded once; third-party static/global variables and one-time init callbacks are shared by all instances. A plugin crash kills the DAW. |
| Browser model database and preview cache | `modelDb`, `browserInit()`, `PreviewCache` (`src/app/Browser.cpp`) | `modelDb` is a single global rebuilt by `browserInit()`; preview workers and cache are shared; one instance's browser refresh affects all. |
| Keyboard/mouse MIDI | global `keyboard::driver` (`src/keyboard.cpp`) | Subscriptions on QWERTY/Mouse input devices are global. Typing in one editor can send notes/CCs to another instance with a MIDI input subscribed; octave/pressed-note state is shared. |
| UI serialization | `Runtime::globalUiMutex()` (`runtime.h/.cpp`), 17 lock sites in `plugin.cpp`/`editor_mac.mm` | All editors, state loads/saves, parameter metadata and parameter lookups across all instances share one recursive mutex. Audio processing does not take it, but host UI calls and editor ticks in other instances wait behind a heavy state load/plugin load/render. |
| Global UI caches | `svgCache` (`src/window/Svg.cpp`), font/NVG handle caches in `ScriptPanel.cpp`, `PanelRuntime.cpp`, `PresentationView.cpp`, `ui::Icon` table | Mostly protected by the UI mutex, but shared across windows; handle caches keyed by one NVG context thrash when editors of different instances draw. |
| MCP discovery | `Document` creates an `McpServer` per instance; `asset::user("mcp.json")`, default port `37492` (`src/app/McpServer.cpp`) | Each VST3 instance binds a loopback server and overwrites the same `mcp.json`. `rack-mcp` reaches only the last writer; extra servers/ports remain until destruction. |
| Settings save / plugin loader lifecycle | `Runtime::retainInstance/releaseInstance` (`runtime.cpp`) | Last instance destruction stops the shared background loader and calls `settings::save()`; one instance's exit can write shared settings/stop work for others. |

### Concrete failure modes

| Severity | Failure |
| --- | --- |
| P0 | A crashing module or plugin in instance A kills the DAW process and all Rack instances. Today this is explicitly listed in `adapters/vst3/README.md`. |
| P0/P1 | A third-party plugin with static/global state behaves correctly for one instance but breaks or cross-talks when two instances load the same library in one process. |
| P1 | Keyboard/mouse MIDI cross-talk between instances (`keyboard::driver` global subscriptions). |
| P1 | Multiple VST3 instances overwrite `<user>/mcp.json`; only one is discoverable and all open servers/ports. |
| P1 | Global UI mutex causes UI stalls and blocks host parameter/metadata queries in other instances while one instance loads state or renders. |
| P2 | Shared settings/theme/language/logger; last-instance settings save and background-loader shutdown. |
| P2 | Global `modelDb`/preview cache/plugin loading; one instance's patch load can load plugins/reactivate browser for all. |
| P2 | `browserInit()`/plugin loading hold the UI mutex while doing synchronous work; a large patch makes other instances' UIs unresponsive. |

## 2. Options

### A. In-process hardening only (keep one process per DAW)

Remove cross-instance leaks: per-context keyboard devices, instance-scoped
browser/model database or lock-protected snapshots, per-instance MCP
discovery/opt-in, split the global UI mutex into per-instance + narrow global
locks, per-context font/icon caches, settings snapshots, multi-instance test
suite.

- **Pros:** lowest latency, low memory (one `libRack` and one copy of each
  plugin library), no IPC/editor rewrite, can be delivered quickly.
- **Cons:** cannot contain crashes; cannot isolate third-party plugin
  globals or one-time plugin init assumptions; shared registry limitations
  remain. A buggy module still takes down Ableton.
- **Verdict:** mandatory as Phase 0 (fixes real bugs and buys time), but not a
  complete multi-instance answer.

### B. One shared worker process per DAW process

A single `rack-vst3-host` worker hosts all Rack instances of that DAW process
over one IPC connection; each instance still has its own `rack::Context` and
engine.

- **Pros:** isolates the DAW from Rack crashes; one `libRack`/plugin copy per
  DAW process, much lower memory than one process per instance; simpler
  lifecycle than per-instance workers.
- **Cons:** all instances share plugin globals/one-time init inside the
  worker; a module crash kills all Rack instances in the worker (DAW
  survives); restarting the worker must restore all instances together.
- **Verdict:** optional low-memory mode later, not the default target.

### C. One worker process per VST3 instance (recommended target)

The VST3 component in the DAW is a thin proxy; every instance spawns its own
`rack-vst3-host` child process running the existing Rack engine/UI code with
its own `Context`, plugin registry and `libRack` instance.

- **Pros:** real crash containment; third-party plugin globals and one-time
  plugin init are per instance; settings, plugin loading, browser, keyboard,
  logger and MCP are naturally scoped per process; one instance can be
  restarted without touching the others; matches how Rack Pro style plugins
  isolate instances.
- **Cons:** more RAM/process overhead (mitigated by lazy plugin loading and
  OS page sharing); synchronous audio/MIDI IPC in the real-time path; remote
  editor rendering/input/dialogs; packaging/signing of helper binary;
  cross-platform IPC layers.
- **Verdict:** target architecture.

### D. Hybrid

Ship A now, then C behind a switch (`RACK_VST3_ISOLATION=process` or a
dedicated build/plugin flavor), keeping the in-process path as a reference
and low-latency fallback. Keep B as an optional shared-worker mode if memory
measurements show per-instance workers are too expensive in real sessions.

## 3. Recommended architecture (C)

```
DAW process                                   helper process (one per instance)
┌───────────────────────────────────────┐     ┌────────────────────────────────────────────┐
│ RackVST3Proxy (VST3 component)        │     │ rack-vst3-host                             │
│  IComponent / IEditController          │ctrl │  RackInstance (reused from today)          │
│  IAudioProcessor / IMidiMapping       │◀───▶│   Context, Engine, Scene, Patch, Document  │
│  - parameter slot mirror + strings    │ IPC  │   ScriptRuntime, PanelRuntime, MCP, ...    │
│  - last-known state / recovery cache  │      │  VstAudioDevice / VstMidiDevice            │
│  - editor NSView (IOSurface / CALayer)│◀════▶│  ParameterSurface                          │
│  - RT audio proxy                     │ shm  │  Headless render loop (Window::Backend)    │
└───────────────────────────────────────┘      └────────────────────────────────────────────┘
```

Only the proxy links the VST3 SDK and OS UI/IPC primitives. The helper links
`libRack` and the Rack module libraries; the DAW process must never load
`libRack` or `.vcvplugin` code in this mode.

### 3.1 Process lifecycle

- Proxy `initialize()` performs a versioned IPC handshake with a new helper
  spawned via `posix_spawn`/`CreateProcess` (avoid `fork()` in a multithreaded
  DAW process). Helper binary lives at
  `RackVST3.vst3/Contents/MacOS/rack-vst3-host` and shares the bundle's
  `Contents/Resources` (`libRack.dylib`, res, translations).
- Do not spawn during factory scanning or `GetPluginInfo`; spawn when the
  first component is initialized (or lazily at first state/active/view/metadata
  request if cold-start cost matters — decide with benchmark).
- One helper per component instance; instance id + generation returned in the
  handshake. Helper loads only Core + the plugins referenced by the patch
  when loading state (reuse `loadPluginsForJson`); full browser scanning can
  be deferred until the editor needs it, keeping idle helper RSS low.
- Parent-death cleanup: helper watches the control channel EOF and kernel
  parent-death notification (`kqueue`/`NOTE_EXIT` macOS, `pidfd`/`prctl` Linux,
  job object kill-on-close Windows); proxy kills helper on `terminate()` and
  cleans the per-instance temp dir. Crash loops use exponential backoff and a
  circuit breaker.

### 3.2 IPC transport

- **Control channel**: bidirectional message channel (`socketpair(AF_UNIX,
  SOCK_SEQPACKET)` on macOS/Linux, named pipe or `WSASocket` with overlapped
  I/O on Windows), length-prefixed binary frames with magic, protocol
  version, type, request id and payload. Synchronous request/response for
  state/init/dialog calls; async notifications for metadata/parameter
  feedback/errors/heartbeat.
- **Shared memory** (`shm_open`/`mmap`, `memfd`, `CreateFileMapping`):
  1. **Audio block buffer** — planar float input (16 main + 2 sidechain) and
     output (16 channels), max block capacity (e.g. 2048 frames), double
     buffered with seqlock/sequence numbers. Size is ~0.5 MB/instance, fixed
     allocation at attach time (no alloc in `process()`).
  2. **Event/parameter rings** — SPSC lock-free fixed-size entries: host
     automation points (slot/param/value/sampleOffset), host MIDI events
     (bytes/sampleOffset), helper MIDI output events, helper parameter
     feedback (slot/value/editing begin/end).
  3. **Editor surface** — macOS `IOSurface` (BGRA, Retina scale) shared via
     Mach port/fd; helper renders into an FBO backed by the surface; proxy
     attaches it to a `CALayer` in its `NSView`. Windows: DXGI shared texture
     or CPU BGRA fallback; Linux: DMA-BUF/GBM or CPU shared memory fallback.
  4. **Metadata table** — double-buffered fixed-size slots (1024 automation
     + hidden MIDI bank described locally): active, title, unit, min/max,
     default, step count, snap, current normalized/plain value, display
     string, generation counter. Proxy reads lock-free; helper publishes
     after state loads/module changes and on value changes.

### 3.3 Audio and MIDI data path

1. Host `process(data)` in proxy: no allocations, no logging, no unbounded
   locking. Copy planar host inputs into shared input block; push automation
   points and MIDI events from `data.inputParameterChanges`/`data.inputEvents`
   into rings; publish block request (`seq`, frames, sample rate).
2. Wake helper audio thread (futex/eventfd/semaphore) and wait for completion
   up to a bounded deadline (e.g. 75% of block duration). Helper thread
   (boosted priority, no locks beyond `Context`'s existing path) processes
   the block through the same `VstAudioDevice`/`VstMidiDevice`/`Engine` code
   as today, applying sample-offset parameter changes/MIDI, then publishes
   output block, MIDI out events and parameter feedback; wakes proxy.
3. Proxy copies outputs to host buffers, drains MIDI output to
   `data.outputEvents`, updates local parameter values/edits.
4. If helper misses the deadline or dies: output silence for that block,
   increment an xrun/diagnostics counter, never block the DAW audio thread
   indefinitely; surface an error to the editor/logger and follow the restart
   policy.
5. MIDI controller `IMidiMapping` (2080 hidden params) stays implemented in
   the proxy exactly as today, converting CC/aftertouch/pitch-bend changes
   into MIDI messages on the input ring. SysEx uses the same event ring.
6. Preserve the existing 1024-slot `ParameterSurface` semantics (slot reuse,
   hidden/readonly while unused, `restartComponent` notifications) and the
   `RKV3` v3 state blob format unchanged. State `setState`/`getState` are
   control-channel RPCs; large archives are streamed/chunked through shared
   memory or a socket stream. `setState` remains synchronous so parameter
   metadata is ready before the host queries it.

### 3.4 Parameter formatting and metadata

- Proxy serves `getParameterInfo`, `normalizedParamToPlain`,
  `plainParamToNormalized` from the shared metadata mirror (lock-free read),
  so host UI calls never depend on the helper being responsive.
- `getParamStringByValue` / `getParamValueByString` ultimately call arbitrary
  plugin `ParamQuantity` code, which only exists in the helper. Keep a cache
  of current-value display strings (pushed by helper on change) for normal
  host displays, and use a bounded synchronous RPC for non-current values /
  parsing (UI thread only, e.g. 20 ms timeout, fallback numeric). Document
  this as a compatibility tradeoff; measure in Ableton/Logic.
- Helper pushes a metadata snapshot after any module add/remove/param mapping
  change; proxy compares generation and calls
  `restartComponent(kParamTitlesChanged | kParamValuesChanged)` as today.

### 3.5 Editor (remote presentation)

- Reuse the existing `Window::Backend` seam (`include/window/Window.hpp`):
  implement `RemoteWindowBackend` in the helper (replacing the host
  `NSOpenGLView` backend from `editor_mac.mm`). Helper creates an offscreen
  `NSOpenGLContext`/FBO bound to an `IOSurface` and runs `window_->step()`
  only while a view is attached (60 Hz timer); `swapBuffers()` publishes the
  frame generation and notifies the proxy.
- Proxy `IPlugView` is a native `NSView` displaying the IOSurface via
  `CALayer` (no OpenGL context in DAW process, no `libRack` symbols).
  Translates `NSEvent` mouse/drag/scroll/key events into the same Rack events
  currently built in `editor_mac.mm` (modifier mapping, key codes, text input,
  focus enter/leave, cursor lock, resize/DPI) and forwards them through a
  dedicated input queue; clipboard is bridged both ways.
- Multiple editor windows in different instances are then fully independent:
  each helper renders only its own surface; no global UI mutex serializes
  their frames. The helper can stop rendering when the view is hidden/closed
  while audio keeps running.
- Rack file dialogs (`osdialog`) and other native panel calls from helper code
  need a small RPC shim: helper asks proxy to run the dialog in the DAW
  process (or a helper-owned panel with activation workaround); result path
  returns over IPC. This should be scoped explicitly in Phase 2 (open/save
  patch, export/import, dialogs triggered by module menus).
- Settings/presentation/script panels stay inside the helper UI exactly as
  today; no UI code moves to the proxy.

### 3.6 Per-instance services in helper processes

- **Settings/logger**: the Settings window consumes `app::SettingsAdapter`
  (`GlobalSettingsAdapter` wraps Rack's process settings/library services);
  load settings read-only into the helper and inject an instance-scoped
  adapter for per-instance UI overrides (theme, language, zoom) where needed;
  do not call `settings::save()` from helper teardown. Logs go to
  `log-vst3-<instanceId>.txt` (or include instance id in messages).
- **Plugin registry/browser**: each helper has its own registry; lazy loading
  by patch keeps memory bounded (`loadPluginsForJson` already exists). Browser
  `modelDb` and preview cache become instance-local; preview files on disk can
  remain shared with per-entry atomic writes.
- **Keyboard/mouse MIDI**: naturally instance-local in each helper.
- **MCP**: each helper owns its `Document`/`McpServer`; discovery must not use
  a single shared `mcp.json`. Proposal: in plugin mode write
  `<user>/mcp-<pid>-<instanceId>.json` (or disable auto-start unless
  `RACK_MCP=on`), add `rack-mcp --instance` / multiple discovery discovery or
  an aggregating config; standalone keeps `mcp.json`. Canonicalize
  `McpServer` discovery path per context.
- **Scripting/presentation/custom panels**: unchanged per-instance in helper;
  no cross-instance caches.

### 3.7 Crash containment and recovery

- Proxy monitors helper liveness via control channel EOF, `pidfd`/kqueue and
  heartbeat. On death: silence audio outputs, mark helper dead, return errors
  to host state calls, and show an in-editor error surface (redo view shows
  "Rack worker crashed — restarting…" with Retry).
- Keep a last-known state archive in the proxy (or shared memory checkpoint):
  the proxy already receives/forwards blobs for `setState`/`getState`; cache
  the latest successful state (optionally checkpointed on helper-side changes
  with a size cap). Restart helper with backoff (e.g. 0.5/1/2 s, max 3 in
  60 s), replay state, re-sync parameter metadata/slots and reattach the
  editor. The DAW project and other instances stay alive.
- Sandboxing (Phase 3): macOS seatbelt/App Sandbox profile giving the helper
  only its temp/user dirs and resources; Windows job objects limits; Linux
  seccomp/namespaces optional. Keep localhost MCP opt-in if network namespace
  is restricted.

## 4. Migration plan and acceptance criteria

### Phase 0 — in-process hardening (ship fast, keep current architecture)

1. **Fix keyboard/mouse cross-talk**: per-context keyboard device state;
   filter subscriptions by `rack::Context*` (`midi::Input` has `context`);
   add a regression test.
2. **MCP — remove shared discovery collision**: disable auto-start when
   `settings::isPlugin` unless `RACK_MCP` explicitly enables it, or use
   per-instance discovery names; make `rack-mcp` discovery safe for multiple
   servers.
3. **Browser/model database**: protect `modelDb` access with a dedicated lock
   or snapshot per instance; refresh generation atomically; keep preview
   cache mutex-guarded; avoid UI lock around expensive work.
4. **Lock split**: replace single `globalUiMutex` with per-instance UI lock +
   narrow global locks for truly global Rack state (plugin registry commit,
   `browserInit`, settings, SVG/font caches keyed per context). Remove
   `globalUiMutex` from `setParamNormalized`/parameter metadata where
   per-instance data suffices.
5. **Settings/logger**: stop last-instance `settings::save()` from overwriting
   concurrent settings; instance-scoped log lines.
6. **Add `RackVST3MultiSmoke`**: create 2–4 components in one host process
   with distinct states/patches, automate different slots, process audio
   interleaved, open/close editor views, save/load state, assert no
   cross-talk; include a module with a static counter test documenting the
   remaining plugin-global limitation.

**Exit criteria:** 4 in-process instances with distinct states/automation/
MIDI pass multi-smoke; keyboard cross-talk gone; MCP discovery has one
deterministic owner or no collisions; UI call max latency under 16 ms with 4
open editors (no state load in progress); documented remaining P0 isolation
limitations.

### Phase 1 — process isolation for engine/state/audio/MIDI (no remote editor yet)

- Introduce `rackvst3-ipc` library (control channel, shared memory, rings,
  process spawn/monitor), `rack-vst3-host` executable (headless
  `RackInstance` + audio thread + state/param handling), and `RackVST3Proxy`
  in the VST3 target.
- Share state codec and `ParameterSurface` logic; keep `RKV3` v3 format.
- Run existing `validator`, `RackVST3Smoke`, `RackVST3EditorSmoke`, and a new
  `RackVST3ProcessSmoke` (proxy + helper round trip) with
  `RACK_VST3_ISOLATION=process`; keep in-process fallback default until green.
- Benchmarks to record: helper spawn time, IPC round trip, audio RTT overhead
  (target P99 < 0.5 ms per block at 48 kHz/128–256 frames; zero xruns over
  10 min × 4 instances), RSS per helper with Core + one patch, memory with
  N instances.

**Exit criteria:** `RackVST3ProcessSmoke` passes; validator clean; no
`libRack.dylib` mapped in the DAW process when isolated; helper crash during
processing leaves host alive and silences output; state blob round-trip
identical to in-process implementation; audio stability benchmark passes.

### Phase 2 — remote editor, dialogs, recovery

- `RemoteWindowBackend` + IOSurface sharing + input/scroll/clipboard/focus
  forwarding; resize/DPI; editor open/close while audio runs.
- Route `osdialog`/native dialogs through proxy RPC.
- Helper restart + last-state restore + error banner in editor; multi-editor
  stress test (4 views, resize/drag/type in parallel).

**Exit criteria:** all editor smoke/visual tests pass in isolated mode;
multiple editors remain independent; helper kill/restart recovers without
affecting other instances or the DAW; no audio dropouts while editing.

### Phase 3 — default isolation, per-instance services, cross-platform

- Per-instance MCP discovery/opt-in and `rack-mcp` selection; per-instance
  logs/settings; browser lazy loading; packaging and codesigning of helper in
  the `.vst3` bundle (hardened runtime, notarization, universal binary).
- Windows/Linux IPC/surface backends; sandboxing; Ableton Live 13 Beta
  matrix (4 instances, save/reopen project, freeze, undo, MIDI/automation).
- Decide default: process-per-instance (C), with shared-worker (B) optional
  for memory-constrained sessions; retain in-process (A) behind an explicit
  fallback flag if needed.

## 5. Key decisions and risks

| Decision | Recommendation | Risk mitigation |
| --- | --- | --- |
| Isolation unit | One helper process per VST3 instance | Lazy plugin loading; measure RSS; offer shared-worker mode later if needed |
| Class IDs / state | Keep current VST3 class IDs and `RKV3` v3 state format | Proxy mirrors parameter layout; state blob forwarded untouched; old/new projects keep automation slots |
| Audio IPC | Synchronous shared-memory block handoff + futex wake | Real-time helper thread, no allocations/locks, bounded deadline, xrun metrics, benchmark before defaulting |
| Parameter display | Metadata mirror + cached strings; bounded sync RPC for arbitrary formatting | Fall back to numeric if helper unavailable; validate in Ableton/Logic |
| Editor | Offscreen helper render via existing `Window::Backend` + IOSurface in proxy | Reuse input translation code; scope native dialog RPC explicitly |
| MCP | Per-instance discovery or opt-in in plugin mode | Standalone behavior unchanged; document `rack-mcp` selection |
| Rollout | Phase 0 hardening now, Phase 1 behind flag, Phase 2/3 before default | Keep in-process fallback until isolated path passes all tests |

## 6. Why not just keep in-process?

In-process hardening fixes the visible leaks (keyboard, MCP, browser, UI
lock) and is worth doing immediately, but it cannot deliver two properties
that matter for a DAW plugin:

1. **Crash containment** — one bad third-party module still terminates the
   DAW session.
2. **Per-instance plugin globals** — Rack plugins were designed around one
   `libRack`/process; static/global caches and one-time init are shared and
   can corrupt audio or state when two instances run in one process.

The proxy + per-instance helper architecture addresses both while reusing
almost all existing Rack code (`RackInstance`, `Context`, `ParameterSurface`,
`Document`, scripting/panels/MCP) unchanged inside the helper.
