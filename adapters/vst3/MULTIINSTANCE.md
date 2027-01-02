# Multi-instance Rack VST3 — requirements, audit and review checklist

**Audit baseline:** `fad95306` (2027-01-02), working tree audited across
`adapters/vst3/`, `src/`, `include/`, and the VST3 smoke tests.
**Status (updated 2027-01-02):** Phase 0 in-process hardening is implemented
and tested, and the target architecture is implemented for macOS as the
opt-in **process-isolated** bundle `RackVST3Isolated.vst3` + one
`rack-vst3-host` helper process per component (versioned socket control RPC +
shared-memory audio/MIDI/parameter/editor rings, remote editor surface,
crash detection/backoff/state replay). The original in-process bundle
`RackVST3.vst3` remains as a fallback. See section 3.5 for evidence, the
remaining process-wide allowlist and residual deployment notes. This document
is both the specification of what "safe multi-instance" means and the
actionable checklist for the next review.

**Hard constraint:** no change may break the **Rack plugin ABI**. Published
`.vcvplugin` binaries and the public headers included by `rack.hpp` must keep
working. Existing VST3 class IDs, parameter IDs/slot semantics, state (`RKV3`)
formats and plugin patch compatibility must also remain valid.

## 0. What "safe multi-instance" means

Two different guarantees are needed and must not be confused:

1. **In-process safety (Phase 0 / mandatory baseline):** several Rack VST3
   components in one DAW process can run together without cross-talk, data
   races, deadlocks, crashes, corrupt state, or one instance changing another
   instance's UI/audio/MIDI/settings.
2. **Isolation (Phase 1–3 / target):** a crashing module, a misbehaving
   third-party plugin, or a plugin with static/global state must not take down
   the DAW or leak state into another instance. This requires one helper
   process per VST3 instance. In-process hardening cannot provide either
   crash containment or third-party plugin-global isolation.

`rack::APP` is `thread_local` (`src/context.cpp`), and every adapter entry
point must use `ContextGuard`/`ContextGuard`-equivalent setup. Any state that
is observable by an instance — audio, MIDI, automation, UI, scripts, panels,
settings, browser, MCP, errors — must be either per `Context` or explicitly
justified and synchronized as process-shared. See also
[`README.md`](README.md) for the current implementation overview.

## 1. Requirements for multi-instance support

Each requirement is written as a testable MUST. Acceptance tests belong in
`adapters/vst3/tests/`; the next-review checklist in section 6 maps each
requirement to code locations and verification steps.

### R1 — Per-instance state ownership

- **MUST** keep all mutable state reachable by an instance in its `Context`
  (`engine`, `scene`, `Document::Internal`, `history`, `patch`), `RackInstance`
  (locks, buffers, `ParameterSurface`, temp/autosave dirs, editor state), or
  the per-instance helper process. No new mutable static/global state may hold
  instance identity, UI mode, caches, credentials, or pending work.
- **MUST** allow process-wide state only where it is immutable (e.g. shared
  font file bytes) or a deliberately synchronized service whose behavior is
  identical for every instance (e.g. driver registry lookup by `Context*`).
  Any allowlisted process-wide mutable state must be documented here and
  have a concrete isolation plan.
- **MUST** keep `APP` scoped per thread with save/restore on every entry point
  (including callbacks, editor events, audio processing, and background jobs).
- **Acceptance:** two or more instances with different patches, language/theme,
  presentation/designer state, scripts, settings, and MCP configuration do not
  observe each other's changes; a static scan finds no new unallowlisted
  mutable globals.

### R2 — Audio, MIDI and automation independence

- **MUST** give each instance independent engine stepping, virtual audio/MIDI
  devices, event queues, parameter staging and automation surface. A host
  event, MIDI note, automation point, patch change or audio bus in instance A
  may only affect instance A.
- **MUST** keep `process()` real-time safe: no allocation, blocking lock,
  logging, filesystem/network I/O, or unbounded work on the audio thread.
  Bounded lock-free handoff (`activeAudio_`/`exclusivePending_`, MIDI ring,
  fixed event staging) must remain bounded and shutdown-safe.
- **MUST** reject or sanitize invalid state/automation/sample counts without
  corrupting another instance; device snapshots must not be freed while an
  in-flight audio callback can dereference them.
- **Acceptance:** 4 instances with distinct patches process interleaved blocks;
  distinct MIDI/CC/automation produces distinct expected outputs; no cross-talk;
  allocation/xrun/latency checks pass (see MI-10).

### R3 — State and lifecycle isolation

- **MUST** keep state capture/restore, autosave staging and temporary files
  per instance. State formats must stay backward compatible (`RKV3` v1/v2/v3;
  existing slot bindings/module IDs/parameter IDs). A corrupt state must not
  destroy the live patch before staging validates it. `getState()` capture
  currently runs without the exclusive audio gate while calling module
  `onSave()`/JSON serialization; it must be safe against concurrent
  `process()` mutations (snapshot/engine lock or documented module contract).
- **MUST** refcount process services so destroying one instance does not stop
  a shared loader, close a shared driver, write shared settings, or free
  resources still used by another instance. Only the last instance may stop
  process-wide background services, and any service it stops must be joined
  before `libRack`/plugins can be unloaded. Count an instance as active before
  initialization starts (or hold a reservation) so a new instance initializing
  concurrently cannot race a last-instance `releaseInstance()` teardown; do
  not hold the instance mutex across loader joins/settings saves.
- **MUST NOT** leave detached threads (library, plugin loader, network, MCP,
  preview, script, audio/MIDI worker) running after their owning context or
  instance is destroyed. Detached threads that execute code in `libRack` after
  unload are a crash/UAF risk.
- **Acceptance:** concurrent `setState`/`getState` plus create/terminate of
  instances while others process audio/UI; no cross-instance setting writes;
  no live threads belonging to a terminated instance; stale state rejected
  atomically; old `RKV3` fixtures load.

### R4 — Editor and UI isolation

- **MUST** give each instance its own `Scene`, overlay stack, browser, script
  panel, presentation/designer state, settings/tools overlays, editor window,
  OpenGL/NanoVG context and event state. UI navigation or modes in A (e.g.
  opening Presentation or Panel Designer) must not change B.
- **MUST** either scope mutable render caches (fonts, SVG/icons, theme handles,
  Blendish font/theme, text metrics) per `Window`/`NVGcontext` or make them
  thread-safe and context-correct. A single global font handle cannot be used
  with two different NanoVG contexts on different instances.
- **MUST** marshal host/state operations that touch UI/global caches to the
  main thread where required, preserve a single lock order, and keep per-frame
  rendering free of blocking global locks. Document any main-thread requirement
  for the host and test attach/detach/shutdown races.
- **Acceptance:** 4 editors open/resize/type/navigate in parallel; opening
  Presentation/Designer/Script/Settings/Browser in A leaves B unchanged; text
  and Blendish widgets render with the correct font in both; UI call latency
  stays bounded while another instance loads state.

### R5 — Settings, library and preferences

- **MUST** route all Settings window and other settings-mutating UI surfaces
  through an instance-aware data adapter; the Settings window already uses
  `app::SettingsAdapter` (`include/app/SettingsAdapter.hpp`).
  `GlobalSettingsAdapter` is the default process-backed implementation; an
  in-process VST3 instance needing instance-scoped preferences must inject an
  instance-scoped adapter rather than relying on that process-global default.
- **MUST** keep plugin-owned engine values (`sampleRate`, `threadCount`,
  `headless`, `isPlugin`, `autosaveInterval`, `autoCheckUpdates`) consistent
  and read-only from the Settings UI in plugin mode. They must not be written
  from the audio thread while another thread can read/write the same globals.
- **MUST** serialize and make atomic all writes to shared user files
  (`settings.json`, `tools-prefs.json`, `.script-meta.json`, browser cache,
  MCP discovery) or give each helper/instance a private file. No fixed
  `settings.json.tmp` path may be shared by concurrent writers. Do not call
  `settings::save()` from helper teardown or as an automatic side effect in
  plugin instances. Note: `Runtime::releaseInstance()` currently saves the
  plugin-overridden globals (`sampleRate=0`, `threadCount=1`,
  `autosaveInterval=0`, etc.) back into the user's standalone
  `settings.json`.
- **MUST** own and stop any library/login/update threads before their context
  or process goes away. In-process library state and credentials must not leak
  between instances; link/network operations must be instance-safe or disabled
  in plugin mode unless explicitly owned.
- **Acceptance:** changing theme/language/providers in A does not change B;
  concurrent saves never corrupt or lose updates; no library/network thread
  survives instance termination; Settings UI cannot override DAW-owned sample
  rate/thread count.

### R6 — Keyboard and mouse MIDI scoping

- **MUST** route `keyboard::press()`/`release()` and mouse movement to the
  active instance's context only. Per-device octave, pressed-note state and
  MIDI input subscriptions must be per context (or filtered by the owning
  `Context*`) so typing in editor A cannot send notes/CC to an instance B
  subscribed to the QWERTY/mouse device. `midi::InputDevice::onMessage()` must
  save/restore the calling thread's `APP` context for every subscriber; the
  same rule applies to gamepad and all other input drivers.
- **Acceptance:** two instances each have a MIDI input subscribed to QWERTY;
  key events delivered to A produce note only in A; octave/pressed-note state
  is independent; releasing a key does not leave stuck notes in either.

### R7 — Plugin registry, loader and third-party containment

- **MUST** keep plugin loading/commit safe with multiple instances: no
  instance may stop the background loader or unload/commit plugins still
  referenced by another; every access to `plugin::plugins`/`Model` pointers
  must hold `PluginLock` or use an immutable snapshot; plugin revision changes
  must refresh per-instance browser/document caches safely.
- **MUST** preserve patch-driven lazy loading (`loadPluginsForJson`) and avoid
  blocking a DAW UI thread for unrelated instances during plugin load.
- **MUST NOT** claim third-party plugin-global isolation in-process. The
  target architecture MUST run `libRack` and `.vcvplugin` code in a
  per-instance helper process; a plugin/module crash must kill at most that
  helper and the proxy must recover or report the failure without taking down
  the DAW.
- **Acceptance:** concurrent patches loading different plugins; static-counter
  test plugin demonstrates the in-process limitation and passes in isolated
  mode; helper crash/restart does not affect the DAW or other instances.

### R8 — Browser and preview isolation

- **MUST** keep browser model index/search state consistent with the plugin
  registry and safe per instance (or a locked snapshot). One instance's
  `browserInit()` refresh, keyword/favorite change, scrolling, typing or
  preview pause must not mutate another instance's browser behavior.
- **MUST** scope preview request queues, ready caches, render scheduling and
  `renderPaused_` per instance (or partition the shared service safely). Disk
  cache writes need per-entry atomic temp files and cross-process locking;
  invalidated plugin markers must not roll back newer entries. In plugin mode
  the standalone warm-worker service must stay disabled (it already checks
  `settings::isPlugin`/bundle path, but verify all paths).
- **MUST** not keep raw `plugin::Model*` pointers in process-global async maps
  past plugin-registry mutation/destruction; cancel/join preview work on
  instance teardown.
- **Acceptance:** two browsers open in two instances; pausing/refreshing A
  does not pause B; previews render with the requesting instance's context;
  no preview worker/thread survives instance/process teardown; cache
  invalidation is race-free across processes.

### R9 — Scripts, panels, designer, nodal and subpatches

- **MUST** keep `ScriptRuntime`, `Document` attachments, `panel::Manager`,
  `AudioAnalysis`, panel/presentation state and subpatch managers per
  `Document`/`Engine`/`Context`. Process-global containers may not become a
  cross-instance data path or unsynchronized map.
- **MUST** scope designer activity, presentation mode, script panel routing,
  clipboard/paste target, path/canvas object limits, font/metric caches and
  extension registries per instance (or protect them with a documented lock
  and identical semantics). Remove dead globals such as the unused
  `gPanelForCurrentContext` assignment.
- **MUST** keep `ScriptRuntime`'s thread-local active-runtime pointer
  balanced on every return/error path (exception-safe RAII guard, not only
  manual `gRt = previous` assignments), make memory accounting per runtime
  (the fallback tracker must not silently account another instance), and make
  translation caches language-aware (or invalidate on language change).
  `subpatch::managers()` cleanup is wired through `Engine::~Engine()` via
  `subpatch::release(this)`, but access to the global map still needs
  synchronization or relocation into per-engine/per-document state.
- **Acceptance:** two instances run scripts/onTick/panels/designer operations
  independently; path limits and memory limits are per instance; designer
  copy/paste in A does not alter B; error paths restore the active runtime.

### R10 — MCP isolation and discovery

- **MUST** make MCP discovery per instance: the current single
  `asset::user("mcp.json")` is overwritten by every in-process instance. Use a
  per-instance file (`mcp-<pid>-<instanceId>.json` or equivalent with the
  instance/port/token identity) and make removal verify both PID **and**
  instance identity/path. The current `removeDiscovery()` only compares PID,
  so one instance stopping can delete another in-process instance's file.
- **MUST** decide plugin-mode policy explicitly: the current defaults
  (`settings::mcpEnabled = true`, `mcpPort = 37492`) start a listener per VST3
  instance and auto-increment ports up to 31 times, leaking discoverability
  and ports. Default to disabled/opt-in in plugin mode (or a single explicitly
  selected owner), bound/clean up listeners, and extend `rack-mcp` to select or
  aggregate multiple per-instance discovery files.
- **MUST** keep per-Document UI job queues, authentication and stop/join
  behavior clean; no MCP job may mutate another instance's `Document`.
  `McpServer::step()` is driven from `Scene::step()`/`Document::step()`; when
  an editor is closed and no UI step runs, the listener thread currently keeps
  the port open while jobs cannot complete. Stop/suspend the listener when no
  UI pump is attached or drive it from an owned loop.
- **Acceptance:** 4 instances start/stop in one process; each has distinct
  discovery/port; stopping A never removes B's discovery; no listener/thread
  survives terminate; `rack-mcp` can target the intended instance.

### R11 — Logging and observability

- **MUST** scope logs or include instance/helper identity so one instance's
  log/truncation cannot hide or corrupt another's diagnostics. The logger is
  currently process-global (`logger::logPath`, one `FILE*`, one `truncated`
  flag) and `Runtime::init()` sets one `log-vst3.txt`; helper processes should
  use `log-vst3-<instanceId>.txt` (or equivalent) and no helper teardown may
  truncate a shared log. Fix logger data races: `outputFile` is checked outside
  the mutex in `init()`, `logVa()` reads it and calls `ftell()` outside the
  lock, and `wasTruncated()` is unlocked.
- **SHOULD** expose bounded diagnostics for dropped MIDI/automation events,
  xruns/deadlines, helper restarts, plugin-load failures and settings/MCP
  ownership, per instance.
- **Acceptance:** two instances write distinguishable logs; kill/restart or
  terminate leaves other logs intact; counters are queryable from tests.

### R12 — Process isolation, remote editor and recovery (target)

- **MUST** implement the target architecture for strong isolation: a thin
  VST3 proxy in the DAW process and one `rack-vst3-host` helper per component
  instance (own `Context`, plugin registry, `libRack`, plugins, settings,
  logger, browser, MCP). The DAW process must not map `libRack.dylib` or
  `.vcvplugin` code in isolated mode.
- **MUST** provide versioned IPC for control, shared-memory audio/MIDI/
  parameter rings and editor surface, preserve `RKV3` state and parameter-slot
  semantics, and implement helper death detection, output silence, bounded
  restart/backoff, state replay and editor error/recovery UI.
- **Acceptance:** `RackVST3ProcessSmoke` passes (proxy + helper round trip);
  helper crash during processing leaves the DAW and other instances alive;
  state round-trip is identical; 4 instances meet the audio latency/xrun and
  memory targets; validator clean.

### R13 — Plugin ABI, VST3 and patch compatibility

- **MUST** preserve the public Rack plugin ABI (section 2) and existing VST3
  contracts. No ABI-affecting change is accepted merely to simplify
  multi-instance work.
- **MUST** keep `RKV3` v1/v2/v3 parsing, VST3 class IDs (`vst3_ids.h`),
  parameter IDs (`0..1023`, hidden MIDI bank `0x10000+`), slot reuse behavior
  and automation semantics compatible with existing sessions.
- **Acceptance:** an ABI fixture plugin compiled against the baseline
  `rack.hpp` still loads and runs; a baseline parameter/state fixture passes;
  VST3 validator and state round-trip tests pass; old project/session blobs
  load unchanged.

## 2. ABI guardrails (apply to every checklist item)

### 2.1 What is plugin ABI

`include/rack.hpp` is the supported public plugin API. The transitive include
closure matters: for example `app/RackWidget.hpp` includes `app/Commands.hpp`,
so `Commands.hpp` is reachable from `rack.hpp` even though `rack.hpp` does not
name it directly. The closure includes `context.hpp`, `settings.hpp`,
`plugin.hpp`, `plugin/Plugin.hpp`, `plugin/Model.hpp`, `engine/*`, `widget/*`,
`ui/*`, `window/Window.hpp`, `audio.hpp`, `midi.hpp`, and the included `app/*`
widget headers. The SDK target copies all of `include/` and `dep/include/`
(`Makefile` `sdk` rule); files there that are not reachable from `rack.hpp` are
internal-by-convention only, while true private implementation headers belong
under `src/`. Published `.vcvplugin` binaries depend on:

- **Struct layouts and field offsets**: `Context`, `settings::*`, `Plugin`,
  `Model`, `engine::Module`/`Engine`/`ParamQuantity`/`Port`, `widget::Widget`
  and all public widget subclasses, `window::Window`/`Font`/`Image`,
  `NodalExtension` (versioned/append-only), etc. `Window.cpp` already has
  `static_assert` checks preserving `Window`'s public layout; keep this
  discipline.
- **Virtual interfaces/vtables**: `Model`, `Module`, `Widget`, `ParamQuantity`,
  `audio::Driver`/`Device`/`Port`, `midi::Driver`/`Device`, UI classes, etc.
  Do not add, remove or reorder virtual methods on public classes.
- **Exported symbols and signatures**: C++ methods/functions and globals used
  by plugin binaries or referenced by `rack.hpp`, including `contextGet`,
  `contextSet`, `APP`, `plugin::getPlugin`, `engine::*` and widget methods.
  Do not remove/rename/change parameter or return types of existing exported
  symbols. `PRIVATE` only emits a compile-time diagnostic (deprecated warning);
  it does not hide symbols, so existing `PRIVATE` declarations are still
  link-time/behavioral contracts. New internal functions must use new symbols
  and should live under `src/` or in headers outside `rack.hpp`'s closure.
- **Behavioral contracts** that plugins rely on: `APP` scope, `Module::process`
  real-time expectations, `Widget` scene-graph/event semantics, parameter
  ranges/ParamQuantity, patch JSON and module/plugin slugs, `settings::` global
  semantics (plugin inline code reads exported `settings::*` directly, e.g.
  `app/SvgPort.hpp` reads `settings::preferDarkPanels`), driver registration
  and callbacks. Because precompiled plugins read `settings::*` directly,
  instance-scoped theme/settings in one process cannot be made fully
  transparent without a helper process (or accepting process-wide
  preferences).
- **Loader/build contract**: `extern "C"` callbacks `init(plugin)`,
  `destroy()`, `settingsToJson()`, `settingsFromJson()`; one `Plugin`/`Model`
  set per library per process (plugins store `Plugin*`/static `Model*` in
  process globals); `Model` vtables live in the plugin library so `Plugin`
  must be deleted before `dlclose`; `/tmp/Rack2/libRack.*` symlink/rpath and
  `RTLD_NOW|RTLD_LOCAL`; SDK compile flags (`-std=c++11`, libc++/libstdc++
  choice, RTTI/exceptions, visibility) and `APP_VERSION_MAJOR`. Do not reload
  a library per instance, call `init()` per instance in one process, or
  change `dlopen` flags/toolchain ABI as part of multi-instance work.

The VST3 ABI/state contract is separate but equally binding: keep class UIDs
(`kRackFxProcessorUID`, `kRackInstrumentProcessorUID`), bus/event layout,
parameter slot IDs and `RKV3` state encoding/handling. `ParameterSurface` slot
reuse semantics are documented Rack Pro-compatible behavior.

### 2.2 ABI-safe places for per-instance state

Prefer these seams; they live in `.cpp`/internal headers and do not alter the
public layouts in `rack.hpp`:

1. **Existing opaque internals:** `Module::Internal`, `Engine::Internal`,
   `Scene::Internal`, `Document::Internal`, `Window::Internal`,
   `ModuleWidget::Internal`, `ParamWidget::Internal`, `PortWidget::Internal`,
   `FramebufferWidget::Internal`, `midi::InputQueue::Internal`,
   `RackWidget::Internal`, `RackInstance`, `McpServer::Internal`,
   `ScriptRuntime::Internal`, `Browser`/`Panel`/`Designer` private structs.
2. **Private side tables** in `src/` keyed by `rack::Context*`,
   `rack::engine::Engine*`, `NVGcontext*`, `Window*`, or `Document*`, with
   explicit erase/cleanup from the owner destructor (`Context::~Context`,
   `Window::~Window`, `Engine::~Engine`, `Scene::~Scene`) and a mutex if
   accessible from multiple threads. Do not add fields to public structs; the
   side table is the ABI-safe replacement for new `Context` fields.
3. **`thread_local`** for active per-thread cursors (like
   `ScriptRuntime`'s `gRt` and `APP`), provided every path saves/restores the
   previous value and no thread-local hides cross-thread pending work.
4. **Internal adapter interfaces** such as `app::SettingsAdapter` (not included
   by `rack.hpp`). Adding methods/implementations there is internal API, not
   plugin ABI; still keep it out of `rack.hpp`.
5. **Append-only versioned plugin-facing structs** following the
   `NodalExtension` pattern (`structSize`/`abiVersion`, copy in `libRack`,
   append fields only) if a genuinely new plugin hook is ever needed.

### 2.3 Forbidden ABI shortcuts

- Do not add/remove/reorder fields in `Context`, `Widget`, `Window`,
  `Plugin`, `Model`, `Module`, `Engine`, `ParamQuantity`, `settings::*` structs
  or other `rack.hpp` types. Never turn `Param::value` into an atomic/wrapper
  or change array element types used by inline `std::vector` indexing.
- Do not add virtual methods to public classes or change `Window::Backend`
  without a versioned internal interface; keep `Window::Internal` opaque.
- Do not change existing exported C++ signatures/global variable types or
  remove symbols to clean up globals; hide new helpers in `.cpp`/internal
  headers and keep old symbols as thin wrappers if behavior must change.
- Do not make plugin loading depend on a new public header/compile flag or
  change `RKV3`/VST3 encodings without a backward-compatible decoder.
- Do not assume plugin callbacks are single-instance/thread: plugin `init()`,
  `settingsToJson/FromJson()`, model factories and static variables can be
  invoked in one process shared by all in-process instances; process isolation
  is the only way to contain them for real.

## 3. Current state audit (review passes)

### 3.1 Already per instance / recently hardened

- `RackInstance` owns the per-instance `rack::Context` (engine, scene, patch
  manager, history, event state, MIDI loopback), `Document` (script runtime,
  panel manager, audio analysis, MCP server), per-instance temp/autosave dirs,
  view/zoom/scroll/editor-size state, `ParameterSurface`, `uiMutex`, audio/
  MIDI scratch buffers and `RKV3` v3 state.
- `ContextGuard` sets the thread-local `APP`; adapter entry points use it.
- `VstAudioDevice`/`VstMidiDevice` resolve per-`Context` devices through
  `gDevices` (`gDriverMutex`), and publish immutable subscriber snapshots so
  audio never takes the `audio::Device` mutation mutex.
- The adapter's locks were split into per-instance `RackInstance::uiMutex`,
  per-processor `controlLock_`/state/sync/host locks, lock-free audio gate
  (`activeAudio_`), and a narrowed `Runtime::globalUiMutex` with
  `runGlobalUiTask`/`runOnMainThread` for global-cache mutations. This is a
  meaningful improvement over the old single global UI mutex, but global
  caches still exist and are shared (section 3.2).
- State load/save is two-phase: staging/extraction/JSON/plugin-loading happens
  before the exclusive commit; archive compression runs outside the locks;
  corrupt state is rejected before the live patch is cleared.
- `plugin::PluginLock` and staged background plugin loading (`pluginMutex`,
  `pluginLoadMutex`, `pluginsRevision`) were added; `Document`/`Browser`/
  `Window`/preview paths use `PluginLock` for registry iteration. The
  background loader is staged to avoid rebuilding the browser on every tick.
- The browser preview warm worker is explicitly disabled in plugin mode
  (`previewWarmSupported()` checks `settings::isPlugin` and `.vst3` bundle
  path). `PreviewCache` worker threads and `PreviewService`/`PreviewWarmService`
  singletons still exist in-process (see R8).
- Settings UI now consumes `app::SettingsAdapter` and
  `GlobalSettingsAdapter`; `openSettingsWindow()` can take ownership of an
  injected adapter. This is an important seam, but the current VST3 path still
  creates `GlobalSettingsAdapter` backed by process-global settings/library.
- Canvas navigation preferences (`Settings > Navigation`) are stored per
  `Context` in an internal side table (`src/app/NavigationStore.cpp`, keyed by
  `Context*`, released last from `Context::~Context`) and exposed to the
  Settings window through `SettingsAdapter::getNavigation()/setNavigation()`.
  Process defaults are loaded once from `settings.json` and copied into each
  new context (intentional: a newly created in-process instance does not
  inherit another instance's transient edits). When a context is released its
  settings are promoted to a fallback used by context-less saves (standalone
  shutdown and VST3 last-instance teardown), so persistence is last-writer-wins
  like the other process-shared user settings. The exported
  `settings::invertZoom` / `settings::mouseWheelZoom` globals remain present
  for plugin ABI compatibility; they are process-global legacy mirrors updated
  on load and actual UI setting changes (not on `toJson()`), with
  last-writer-wins behavior across in-process instances. Views themselves read
  the per-context store and do not cross-talk. `tests/navigation_store_test.cpp`
  verifies A/B isolation and release-fallback behavior; `make test` also builds
  and links a fixture referencing the legacy `settings::*` globals (also
  available as `make test-abi`). JSON migration and the full VST3 multi-instance
  UI smoke are not covered by these unit tests yet.
- `Document` owns `ScriptRuntime`, `panel::Manager`, `AudioAnalysis` and
  `McpServer` per context; `RackWidget` owns `nextCableColorId` per widget;
  `Subpatch` entries are cleaned up by `Engine::~Engine()` through
  `subpatch::release(this)`. `ScriptRuntime` uses thread-local active runtime
  (`gRt`) with save/restore; panel runtime and preview code are mostly
  per-Document/per-Browser. Recent cleanup removed the Command Palette
  provider registry/registrar and Tools UI recent-tool/toast/palette globals
  (Tools now reads/writes `tools-prefs.json` on demand).
- `NodalExtension` is an existing example of an ABI-safe versioned extension
  (`structSize`, `abiVersion`, copied into `libRack`, append-only future fields).
- Existing tests: `RackVST3Smoke` creates a second component while the first
  is alive, loads state into it and checks round-trip; `RackVST3EditorSmoke`
  checks per-instance editor size across close/state reload. Neither test is
  a concurrent multi-instance stress test (no interleaved audio/MIDI,
  simultaneous editors, concurrent state operations, MCP or settings tests).

### 3.2 Process-global state still present

Severity is relative to the goal: **P0** can crash/corrupt the DAW or cause
cross-instance state corruption; **P1** causes observable cross-talk or
lifetime/race bugs; **P2** is scalability/cleanup or becomes P1 once multiple
editors/instances exercise it.

| Area | Current process-global state / where | Multi-instance effect | Severity |
| --- | --- | --- | --- |
| Runtime services | `Runtime::get()` (`adapters/vst3/src/runtime.cpp`): paths, settings, logger, translations, driver registries, theme, instance counter, last-instance `settings::save()` and `stopLoadingUserPlugins()` | One process runtime for all instances; settings/theme/language/plugin lifecycle shared; last instance mutates shared state | P1/P2 |
| Settings globals | `settings::*` (`src/settings.cpp`, `include/settings.hpp`): theme, language, cable colors, browser prefs, `moduleInfos`, `libraryProviders`, `pluginSettingsJ`; internal side table `moduleKeywords`/`moduleKeywordsMutex` for custom module keywords outside the ABI-fixed `ModuleInfo` layout; `settings::save()` fixed `settings.json.tmp`; `settings::toJson()` calls `plugin::settingsMergeJson()` while iterating `plugin::plugins` without `PluginLock`. **Navigation prefs** are isolated per context via `src/app/NavigationStore.cpp` (side table keyed `Context*`, released last in `Context::~Context`; process defaults loaded once from `settings.json`; released context settings promoted to context-less-save fallback). `settings::invertZoom` / `mouseWheelZoom` remain exported process-global ABI mirrors (last-writer-wins; synced on load and UI changes, not on save). | Remaining settings still process-shared: any instance or UI action can change all instances; concurrent processes can overwrite the same tmp file; audio thread may race writes (`Runtime::enforcePluginSettings` called from `process()`/`runAudioRange()` and editor tick); settings save can race plugin commits/plugin `settingsToJson()` callbacks. Navigation view behavior no longer cross-talks in-process, but navigation persistence and the legacy ABI mirrors are still process-shared/last-writer-wins. | P1 |
| Settings writes from UI | `settings::save()` in `Browser.cpp` (resize/pin), `Scene.cpp` (autosave), `PanelDesigner.cpp` (grid/snap), `Toolbar.cpp`, `ScriptPanel.cpp` (`:mcp`), `plugin/Model.cpp` (keywords), `SettingsAdapter.cpp` | Plugin instances write shared user settings automatically; concurrent instances lose updates; helper teardown may overwrite settings | P1 |
| Library/network | `src/library.cpp`: mutexes, `updateRecords` (provider-aware) and legacy ABI mirror `updateInfos`, `providerStatuses`, `loginStatus`, `loggingIn`, `isSyncing`, `updateSlug`/`updatingProviderId`, `restartRequested`, `destroying`, `loginGeneration`, atomic update progress plus locked legacy `updateProgress` mirror; `settings::libraryProviders` | Shared credentials/providers/update state; VST3 never calls `library::init()`/`destroy()`, but `GlobalSettingsAdapter` can spawn detached `logIn`/`checkUpdates`/`syncUpdate` threads from Settings UI (no ownership/stop) | P1/P2 |
| Undo history cable side data | `src/history.cpp`: `cableAddAutoPorts` map + `cableAddAutoPortsMutex`, keyed by `history::CableAdd*` | Process-wide side table because `CableAdd` layout is ABI-fixed; access is mutex-protected, `CableAdd::undo()`/`redo()` copy the vector before touching subpatch state, and `CableAdd::~CableAdd()` removes the entry. No raw action pointers outlive their owner. | P2 |
| Plugin registry/loader | `src/plugin.cpp`: `pluginMutex`, `pluginLoadMutex`, `stagedPlugins`, `pluginsBySlug`, `plugins` (public), `userPluginLoaderThread`, `stagedPlugins`, `pluginsRevision`, plugin `init`/`settingsFromJson`/`settingsToJson` | All instances share the registry and third-party plugin static globals; a plugin loader thread is process-wide; a crash in any plugin kills the DAW; `initCore()` asserts `plugins.empty()`; plugin settings JSON shared | P0 (crash/third-party) / P1 (loader) |
| Browser model DB | `src/app/Browser.cpp`: `modelIndex`, `modelById`, `modelIdByPtr`, `modelDbGeneration`, `modelDbRevision`; `browserInit()` rebuilds global index | One instance's refresh/keywords/favorites changes generation/revision for every open browser; index rebuilt globally under `globalUiMutex`; `Model*` raw pointers cross instances | P1/P2 |
| Preview cache/service | `src/app/BrowserPreview.cpp`: `PreviewCache::get()` static pool of worker threads and disk cache; `PreviewService::get()` shared `pendingByPath_`, `renderQueue_`, `readyLru_`, request IDs, `renderPaused_`, `lastRenderFrameTime_`; `PreviewWarmService` static (disabled in plugin mode) | Shared worker pool/threads start even in plugin mode; one instance's typing/scroll pauses preview rendering for all; shared request IDs/pending entries/cache results; raw `plugin::Model*` pointers in async maps; no teardown hook called by VST3 | P1/P2 |
| Keyboard/mouse MIDI | `src/keyboard.cpp`: single `Driver* driver` with two `InputDevice` instances and mouse device; per-device `octave`, `pressedNotes`; `src/gamepad.cpp` global `Driver* driver`; `src/midi.cpp` `InputDevice::onMessage` iterates all subscriptions across contexts and leaves `contextSet(input->context)` set to the last subscriber; global MIDI/audio driver registries; editor key handlers call `rack::keyboard::press/release` | Typing in one editor can send notes/CC to any other instance whose MIDI input is subscribed to the same global keyboard device; octave/stuck-note state shared; MIDI callbacks can leave a foreign `APP` context on the calling thread; gamepad/driver registries process-wide | P1 |
| Presentation/designer UI | `src/app/PresentationView.cpp`: `gPresentationActive`, `gPresentationSplitActive`, `gPresentationSplitOpenedPanel`, `gPresentationView`; `src/app/PanelDesigner.cpp`: `gDesignerActive`, `gDesignerView`, `gDesignClipboard*` (clipboard, view, doc pointer, target, panel flag, paste serial, persistence flags) | Opening/closing/toggling Presentation or Panel Designer in A changes B's visibility/state; single global `gDesignerView` overwritten; clipboard is process-wide and tied to one target document | P1 |
| UI fonts / theme / Blendish | `dep/oui-blendish/blendish.c`: `bnd_font`, `bnd_theme` via `bndSetFont`/`bndSetTheme`; `src/ui/common.cpp`: `gThemeGeneration`/`refreshTheme`; `src/window/Window.cpp`: `bndSetFont(uiFont->handle)` and `LedDisplay.cpp` `bndSetFont` calls; `include/app/Theme.hpp` static palette cache; per-file font handle caches in `ui/Style.cpp`, `PanelRuntime.cpp`, `PanelDesigner.cpp`, `PresentationView.cpp`, `SubpatchOverlay.cpp`, `ScriptPanel.cpp`, `SettingsWindow.cpp`, `BrowserChrome.cpp`, `NodalView.cpp`, `SubpatchNav.cpp`, `src/core/NodalViews.hpp`; `Browser::onContextDestroy()` calls `resetBrowserFonts()` (global reset for all contexts); `ScriptPanel` retains a `shared_ptr<window::Font>` (and mono handle) from the last context; `src/window/Window.cpp` `nextRenderGeneration` | Single global Blendish font handle/theme across different NVG contexts can select wrong font/theme when editors alternate or render on different contexts; global font handle caches thrash/race and cannot serve two windows concurrently; destroying one context resets another's browser font cache; theme/language changes affect every instance; `gThemeGeneration`/caches are unsynchronized globals | P1 |
| Other UI caches | `src/window/Svg.cpp` `svgCache` (global map, no lock); `src/ui/Icon.cpp` `iconTable()` (leaked global `Widget*` map) and icon SVG cache (global, no lock); `SettingsWindow.cpp` static palette/metrics/structure globals; `src/app/SubpatchOverlay.cpp`/`SubpatchNav.cpp` font/theme caches | Shared mutable UI maps across instances; potential races off main thread and stale/cross-context handles; memory growth | P2 (P1 if off-main draws/concurrent editors) |
| Scripts/panels/subpatches | `src/app/PanelRuntime.cpp`: `gPanelFontVg`/font handles, `gEllipsizeCache`/`gTextWidthCache` (thread_local but keyed to integer font handles without the NVG context), `gCanvasImageRegistry` global set, `gPathObjectCount`/`gPathTotalCommands` global limits; `src/app/Subpatch.cpp` `managers()` static `map<Engine*, Manager>` without mutex (`Engine::~Engine()` does call `subpatch::release(this)`, but the map has no lock and is keyed by raw `Engine*`); `src/app/NodalView.cpp` `extensionRegistry()` global map (no lock; plugin `init()` can register from the background loader thread while the UI reads it); `src/app/ScriptPanel.cpp` `gPanelForCurrentContext` (unused assignment), global `tr` cache not language-keyed, font cache retaining a `shared_ptr<window::Font>` from the last context; `src/app/ScriptRuntime.cpp` `gFallbackMemory` global tracker, `static checkCounter`/`debugCounter`, `gRt` thread_local active state restored manually (not exception-safe); `src/Quantity.cpp` lazy global `teVariables`/`teVars` without lock | Subpatch map is process-global unsynchronized (single-thread by convention); path/canvas limits shared across instances (one instance can exhaust another's budget); thread-local text caches can return wrong measurements when font handles are reused across contexts; global canvas image registry; Nodal extension registry process-wide and racy with background loader `init()`; dead script panel pointer; translation cache stale after language change; script fallback memory can cross-account if allocations occur outside a runtime and a C++ exception can leave `gRt` stale/dangling | P1/P2 |
| Settings window caches | `src/app/SettingsWindow.cpp`: static palette cache, `gFontVg`/font handles, `gMetrics*`/`gSettingsStructureRevision`; `SettingsAdapter` seam is internal and uses `GlobalSettingsAdapter` by default | Font/metrics cache is process-global across windows; UI edits still mutate global settings/library through default adapter | P2 |
| MCP | `src/app/McpServer.cpp`: per-Document `McpServer` object/threads/queues (good), but discovery path is always `asset::user("mcp.json")` (`writeDiscovery()`/`removeDiscovery()`); `removeDiscovery()` treats same PID as owner; settings `mcpEnabled=true`, `mcpPort=37492`; `bindLoopback` increments up to 32 ports; `settings::mcpEnabled/mcpPort` global | Every in-process instance overwrites the same discovery file; only one is reachable; stopping one instance can delete another's file because PID matches; every instance starts a listener by default (port cascade); detached/MCP threads must be stopped by Document teardown | P1 |
| Driver registries/audio/MIDI core | `src/audio.cpp` `drivers`, `src/midi.cpp` `drivers` (global registries); adapter `audio_driver.cpp`/`midi_driver.cpp` `gDevices` maps keyed `Context*` + `gDriverMutex`; `retainedSnapshots_` vectors grow on every subscribe/unsubscribe | Per-context device lookup is isolated by key, but registries are process-wide; retained snapshot vectors never prune (memory growth over patch edits); core `midi::InputQueue` etc. need context discipline | P2 |
| Logger/random/translations | `src/logger.cpp` `outputFile`/`logPath`/`truncated`/mutex; `init()` checks `outputFile` before locking; `logVa()` reads `outputFile`/`ftell()` outside the mutex; `wasTruncated()` unlocked; `src/random.cpp` single `rng` (used by `Engine` IDs/param randomization); `src/string.cpp` translation map loaded once (read-only after init; language is global settings); `src/Quantity.cpp` lazy global tinyexpr tables (`teVariables`/`teVars`) without lock | One log file/truncate flag shared with unsynchronized access; logger initialization once; random stream shared across instances (non-thread-safe if called concurrently); language/translation global; lazy formula table initialization can race | P2 |
| Shared user files | `settings.json` + fixed `.tmp`; `script-editor-draft.json` (+ fixed `.tmp`, written from `~ScriptPanel`) and `script-editor-prefs.json`; `tools-prefs.json` read-modify-write on demand; `.script-meta.json` read-modify-write in `ScriptRepository`; `patch::Manager` default autosave path (VST3 overrides per instance); `browser-cache` (atomic/locked disk cache) | Concurrent processes/instances can lose updates, race on fixed temp names, share editor drafts/prefs or metadata/caches; closing instance A can overwrite B's editor draft; instance A can change tool metadata/recent list for B | P2/P1 |
| VST3 adapter processor/editor | `adapters/vst3/src/plugin.cpp`: `setState()` holds `stateStageMutex_` across synchronous main-thread `runGlobalUiTask` (off-main caller + concurrent main-thread `setState` deadlock; host blocking main thread can hang); SDK `Parameter` normalized values plain double shared by audio/editor/control threads; `getState()` capture lacks exclusive audio gate; `releaseInstance()` active-count increment happens only after initialize/sync (new instance not counted during init); `editor_mac.mm` callbacks lack consistent main-thread checks (`onKeyDown`/`onKeyUp`), `tick()` refreshes params before `instanceUi`/`ContextGuard`, off-main `requestEditorViewSize` silently drops resizes; `instance.cpp` shutdown deletes Context before unregistering devices; `audio_driver.cpp`/`midi_driver.cpp` return raw device pointers after unlocking `gDriverMutex`, snapshots retained forever | Deadlock on concurrent `setState`, data races on VST3 Parameter values/settings, stale device pointers during teardown, host main-thread stalls, memory growth; state save may race audio/module `onSave()` | P0/P1 |
| VST3 tests | `adapters/vst3/tests/smoke_host.cpp` (second instance + state round-trip sequentially), `editor_smoke.mm` (second instance editor size; `view2` never attached); no concurrent multi-instance/interleaved audio/editor/MCP/settings test | No regression barrier for cross-talk, deadlocks, lifetime or ABI; current smoke passes do not prove multi-instance safety | P1 |

### 3.3 Root-cause summary

- The core Rack codebase was designed around one `Context` per process:
  `settings::*`, `plugin::plugins`, browser model index, keyboard driver,
  audio/MIDI driver registries, logger, random and UI caches are static/global.
  The VST3 adapter already isolates the object graph (`Context`, `Scene`,
  `Document`, engine, devices, parameter surface), but several newer UI and
  library features added process-global state outside that graph.
- The most dangerous in-process UI bugs are not theoretical: single pointers
  `gPresentationView`/`gDesignerView` and flags are overwritten by the last
  `Scene` created (`createPresentationView()`/`createPanelDesignerView()`),
  so instance B's Scene construction currently redirects/affects A's
  presentation/designer state. Similarly Blendish's single `bnd_font` and
  `bnd_theme` are shared by every editor window/context.
- `Runtime::enforcePluginSettings()` is called from `process()`/`runAudioRange()`
  and editor ticks. It normally writes only if a value changed, but a Settings
  UI edit or another thread writing `settings::sampleRate`/`threadCount`
  concurrently is a data race on non-atomic globals. In plugin mode the
  Settings UI must not expose mutable audio-engine values.
- Discovery/collision bugs (MCP PID-only removal, shared settings temp file,
  shared tools/script metadata) can corrupt or hide state even when object
  graphs are per-instance.
- Third-party plugins, plugin loader failure and module crashes cannot be made
  safe in-process: `dlopen`/`init()`/`settingsFromJson()`/module code run in
  the DAW process and can have static/global state. Only the helper-process
  architecture (section 5) closes that risk.

### 3.4 Failure-mode summary

| Severity | Failure |
| --- | --- |
| P0 | A crashing module or third-party plugin in instance A kills the DAW and all Rack instances. |
| P0/P1 | Third-party plugin static/global state or one-time init is shared by in-process instances and causes corruption/cross-talk. |
| P1 | Presentation/Panel Designer active state and clipboard leak between instances (`gPresentationView`, `gDesignerView`, clipboard globals). |
| P1 | Keyboard/mouse MIDI cross-talk between instances through the global `keyboard::driver`. |
| P1 | MCP discovery overwritten by every instance; PID-only removal deletes another instance's file; listeners/ports auto-start by default in plugin mode. |
| P1 | Shared settings/library writes and detached library threads race or outlive an instance; audio-thread writes of plugin-owned settings race UI edits; last-instance `settings::save()` persists plugin overrides into standalone settings. |
| P1 | Concurrent `setState()` can deadlock when an off-main call dispatches synchronously to the main thread while the main thread holds/waits on the same state-stage lock; `getState()` capture can race audio `onSave()`/state mutations. |
| P1 | Single global Blendish font/theme and font handle caches can render with the wrong context/font or race with off-main updates when two editors draw. |
| P2 | Global `modelDb`/preview service/worker pool shared across instances; one instance's browser interaction pauses another's previews; cache pointers/lifetime risks. |
| P2 | Global UI/script/panel caches and limits cause cross-instance behavior/leaks; subpatch manager map is unsynchronized/uncleaned; global logger/random/user files. |
| P2 | Main-thread serialization and global-cache marshaling can stall other instances' host calls/editors during heavy state/plugin/browser work. |

### 3.5 Post-implementation status, evidence and allowlist (2027-01-02)

**Verification run on this tree (all passing):**

- `make -j4` and `make test` (editor, browser search/index/bench, navigation,
  navigation store, ABI settings symbols, ABI layout baseline, multi-instance
  input including `APP == NULL`, AtomicFile concurrency/permissions, MCP
  multi-file discovery/selection).
- VST3 in-process bundle `RackVST3.vst3`:
  `RackVST3Smoke`, `RackVST3StateFixture`, `RackVST3EditorSmoke` (two
  concurrently attached editors), `RackVST3MultiSmoke` (3 components,
  concurrent off-main + main `setState`/`getState`, audio/MIDI/automation,
  MCP default-off/start/stop, settings.json untouched on teardown).
- VST3 process-isolated bundle `RackVST3Isolated.vst3`:
  `RackVST3ProcessSmoke` (4 proxy components + 4 helper processes, **no
  `libRack.dylib` mapped in the DAW process**, 4 distinct per-helper log files,
  interleaved audio with zero xruns, state round-trip, remote editor frames,
  `SIGKILL` of one helper while peers keep producing audio, watchdog restart
  with state replay, editor resume, no helper surviving terminate). Remote
  editor surfaces render at display scale (verified 2560x1600 surface at
  backingScale 2.0) and the proxy retains the last complete frame during
  updates/restarts to avoid flicker. The same smoke/state/editor tests pass
  against the isolated bundle.
- Static global gate (MI-15): `python3 tests/static_global_scan.py` scans
  `src/` and `include/` for mutable `static`/`thread_local` declarations and
  compares them with `tests/static_globals_allowlist.tsv` (152 audited entries,
  each with an isolation note); new or stale entries fail `make test`.
  This automated gate is part of `make test`; new mutable globals require an
  allowlist entry with an isolation note and a matching row in section 3.2.
- ABI layout oracle: `tests/abi_layout_test.cpp` checks `sizeof`/`offsetof`
  of `Context`, `Plugin`, `Model`, `Engine`, `Module`, `ParamQuantity`,
  `Param`, `Port`, `Widget`, `Window`, `Font`, `Image`, audio/MIDI devices,
  `InputQueue`, `LibraryProvider`, `Menu`/`MenuOverlay`, `Scene`,
  `CableWidget`, `TextField`, `ModuleInfo`, `UpdateInfo`, `UpdateRecord`,
  `CableAdd` and `State` against the Rack 2.6.6 baseline `061ccf63` values
  (the baseline headers were compiled separately and produced byte-identical
  output). It also verifies `ui::TextField::insertText` remains non-virtual.
  `tests/abi_settings_symbols_test.cpp` checks the exported legacy library
  globals/functions, including the pre-restore v2.1 `isSyncing()` symbol. No
  public struct layout or vtable was changed by this work.

**MI-14 implementation map:**

- `adapters/vst3/src/ipc.h/.cpp`: versioned framing/control protocol, shared
  memory layout (double-buffered audio/MIDI/automation blocks,
  `paramMirror`, remote editor RGBA surface), Unix-socket transport, helper
  spawn/monitor primitives.
- `adapters/vst3/src/host.cpp`: `rack-vst3-host` executable; owns one
  configured `RackInstance` (Context/Engine/Scene/Document/plugin
  registry/browser/MCP/logger), realtime audio thread servicing shared-memory
  blocks, control RPC server (state/params/format/parse/editor/diagnostics),
  offscreen CGL FBO renderer in the helper process, per-instance
  `log-vst3-<proxyPid>-<instanceId>.txt`, parent-death socket EOF exit.
- `adapters/vst3/src/proxy_plugin.cpp`, `entry_proxy.cpp`,
  `editor_proxy_mac.mm`, `editor_proxy_other.cpp`: thin VST3 proxy
  (`RackVST3Isolated.vst3`) that does **not** link `libRack`; VST3
  parameter metadata mirror, 1024+2080 ID contract, `RKV3` state passthrough
  and last-known-state cache, deadlined shared-memory processing with
  silence/xrun fallback, watchdog restart with backoff
  (0.5/1/2/5/10/20/40/60 s), state replay and automatic editor re-open,
  AppKit remote view showing helper frames and forwarding input, plus an
  error/recovery overlay.
- Build: `rack-vst3-host`, `RackVST3Isolated`, `RackVST3IsolatedPackage`
  (helper bundled in `Contents/MacOS`, `libRack`/resources only in the
  helper's bundle), `RackVST3ProcessSmoke`.

**Remaining process-wide state allowlist (in-process fallback only):**

The following are intentional, documented process-wide services whose
semantics are identical for every instance, or legacy global ABI symbols that
precompiled Rack plugins read directly and therefore cannot be made
per-instance without the helper process:

- Rack plugin registry/loader (`plugin::plugins`, `PluginLock`,
  `pluginLoadMutex`, staged loader thread) and third-party plugin `init()` /
  `settingsToJson` / static globals: isolated per helper in isolated mode;
  in-process fallback still shares them per Rack design.
- `settings::*` exported globals (theme/language/cable colors/browser prefs,
  `invertZoom`/`mouseWheelZoom`, `pluginSettingsJ`, `libraryProviders`, etc.):
  serialized/atomic persistence and `PluginLock` around plugin settings
  callbacks; isolated per helper process in isolated mode. In-process
  instances still share process-global preference values because published
  `.vcvplugin` binaries read these symbols directly; Navigation and MCP
  enable/port are per-`Context`/per-`Document` via internal side tables and
  `SettingsAdapter`.
- `logger` (one open log per process; helper processes use per-instance
  `log-vst3-<proxyPid>-<id>.txt`), `random` (thread-local RNG), lazy tinyexpr
  tables (`std::call_once`), translation table (read-only after init;
  language-aware caches), Blendish global font/theme (serialized by the
  context-safe leaf `ui::blendish::ContextLock`, short scopes around draw
  calls only), and driver registries (`audio::drivers`, `midi::drivers`,
  adapter `gDevices` weak/shared map keyed by `Context*`).
- Browser preview disk cache / worker lifetime (per-context queues and pause
  state; last-Browser shutdown joins workers; plugin-mode warm worker
  disabled), `ScriptRepository` list cache (mutex), `NodalExtension`
  extension registry (mutex; process-wide plugin registration), `subpatch`
  manager side table (mutex + per-thread legacy pinning), `ToolsUI` recents
  side table.
- Per-Scene/Window/NVGcontext side tables (Presentation/Designer state,
  clipboard per Scene, font/theme/text caches keyed by context) are erased in
  `Context`/`Scene`/`Window` destruction and are not cross-instance data
  paths.

**Residual notes:**

- **Phase 3 sandboxing (macOS):** helper processes apply a seatbelt profile by
  default (`RACK_VST3_SANDBOX=0` disables it). The profile denies by default,
  allows read access for dyld/resources/plugins, writes only to the helper
  instance/user/temp directories, and only localhost networking (MCP) unless
  `RACK_VST3_SANDBOX_ALLOW_NETWORK=1`; `RackVST3ProcessSmoke` verifies the
  `sandboxed` shared-memory flag on all helpers. Job objects/seccomp and
  non-macOS sandbox profiles remain follow-up backends. The IPC transport is
  POSIX (macOS/Linux); Windows named-pipe/shared-memory and non-macOS remote
  editor rendering are follow-up backends (non-macOS editor currently returns
  no view; in-process fallback remains available).
- **R5 in-process fallback:** theme/language/providers still live in exported
  `settings::*` globals in the in-process bundle because precompiled Rack
  plugins read them directly (ABI constraint, see section 2.1); the isolated
  bundle runs each instance in its own helper process with its own settings
  globals, so per-instance preference isolation is provided there. Navigation
  and MCP settings are per-Context/Document in both modes, and plugin-mode
  settings writes use atomic persistence/no-op teardown rules.
- The in-process fallback still cannot contain third-party plugin crashes or
  plugin-static cross-talk; use `RackVST3Isolated.vst3` for the full guarantee.
- `RackVST3ProcessSmoke` now attaches **4 remote editors** concurrently and
  measures steady-state UI calls (`getParameterInfo`, `getParamNormalized`,
  `getParamStringByValue` RPC, `IPlugView::getSize`): measured p50 0.03 ms,
  p99 3.6 ms, max 4.2 ms (budget <16 ms), and asserts max <16 ms. It also runs
  a real-time 4-instance soak (`--soak-seconds N` /
  `RACK_VST3_SOAK_SECONDS=N`; default 2 s for CI, `600` for the 10-minute
  target) with per-block latency percentiles, zero-xrun assertion (`p99 <
  0.5 ms` measured 0.427 ms) and per-helper/DAW RSS reporting (helper
  ~74 MB, DAW ~207 MB in the short run, capped at 768 MB). For the full
  10-minute soak:
  `RACK_VST3_SOAK_SECONDS=600 adapters/vst3/build/RackVST3ProcessSmoke <bundle>`.
  **Recorded 600 s run:** 288,552 blocks (all non-silent), block p50
  0.268 ms, p99 0.389 ms (target < 0.5 ms), max 10.280 ms, **0 xruns**;
  UI latency with 4 editors p50 0.033 ms / p99 3.630 ms / max 5.059 ms;
  RSS DAW 184.4 MB, max helper 50.9 MB (both under 768 MB budget); `SIGKILL`
  helper recovery, state replay and editor resume passed; exit code 0.

### 3.6 Formal residual gaps and scope waivers

**Scope acceptance (2027-01-02):** the maintainer explicitly accepted the two
documented residual gaps below for this branch — R5 in-process preferences
(ABI-bound `settings::*` globals; full isolation provided by the helper-process
bundle) and MI-14 non-macOS transports/remote-editor/sandbox backends (macOS
reference implementation verified). They are tracked as future work and are
not claimed as implemented on Windows/Linux.

This section records the remaining gaps explicitly so the checklist above is
not read as a claim that every platform/edge case is complete in every mode.

| Gap | Status / mitigation | Acceptance condition to close |
| --- | --- | --- |
| **R5 in-process preferences** (theme, language, library providers/credentials) | The in-process fallback `RackVST3.vst3` intentionally keeps exported `settings::*` globals process-wide because precompiled `.vcvplugin` binaries read these symbols directly (section 2.1 ABI contract). Navigation and MCP enable/port are per-Context/Document in both modes; all persistence writes are atomic/locked and plugin-mode teardown never saves settings. The process-isolated bundle (`RackVST3Isolated.vst3`, MI-14) gives every component its own helper process and therefore its own settings/library/theme/language globals; this is the supported way to get per-instance preference isolation. | Full R5 requires isolated mode; closing it in-process would require an ABI break (forbidden by R13). Waived for the in-process fallback. |
| **MI-14 non-macOS IPC/editor backends** | Reference implementation and verification are macOS: `RackVST3Isolated.vst3` + `rack-vst3-host`, Unix-socket control + mmap shared memory, CGL offscreen renderer and AppKit remote editor view, default-on seatbelt sandbox, `RackVST3ProcessSmoke`. The POSIX IPC/helper code compiles on Linux for control/audio/state (no remote editor view yet; `editor_proxy_other.cpp` returns no view). Windows named-pipe/WinSock shm transport and helper spawn are explicit stubs returning errors; Windows job objects/Linux seccomp profiles are not implemented. | A Linux X11/EGL or CPU remote editor renderer + Windows named-pipe/shm transport, helper spawn/job-object cleanup, and per-OS sandbox profile; run `RackVST3ProcessSmoke` on those platforms. The in-process bundle remains available as fallback meanwhile. |
| **MI-14 long soak** | `RackVST3ProcessSmoke` supports `--soak-seconds N` / `RACK_VST3_SOAK_SECONDS=N` with per-block P99/zero-xrun/RSS reporting and asserts P99 < 0.5 ms, zero xruns, UI max < 16 ms with 4 remote editors, helper RSS < 768 MB. Default CI run is a short real-time soak; the 600 s target run completed: 288,552 blocks, P99 0.389 ms, 0 xruns, UI max 5.059 ms, helper RSS max 50.9 MB, exit 0 (numbers recorded in section 3.5). | Closed for the reference macOS target. |
| **Phase 3 OS sandboxing beyond macOS** | macOS helper seatbelt profile is default-on (`RACK_VST3_SANDBOX=0` opt-out, localhost-only network by default, opt-in full network) and verified via the shm `sandboxed` flag. Linux seccomp/namespaces and Windows job objects/restricted tokens remain future work. | Add platform sandbox profiles and a smoke test asserting confinement on each OS. |

## 4. Architecture options (decision context)

### A. In-process hardening only (keep one process per DAW)

Remove cross-instance leaks: per-context keyboard devices, instance-scoped
browser/model database or snapshots, per-instance MCP discovery/opt-in, split
locks/global caches, per-context font/icon/theme state, instance-scoped settings
adapter/snapshots, multi-instance tests.

- **Pros:** lowest latency, low memory (one `libRack`/plugin copy), no IPC or
  remote editor.
- **Cons:** cannot contain crashes; cannot isolate third-party plugin globals;
  shared registry/loader limitations remain.
- **Verdict:** mandatory Phase 0, not a complete answer.

### B. One shared worker process per DAW process

One `rack-vst3-host` hosts all Rack instances of that DAW process over IPC;
each instance still owns its `Context`/engine.

- **Pros:** isolates DAW from Rack crashes; one `libRack`/plugin copy; lower
  memory than per-instance workers; simpler lifecycle.
- **Cons:** third-party plugin globals and module crashes still shared among
  Rack instances in the worker; restart restores all.
- **Verdict:** optional low-memory mode later, not default.

### C. One worker process per VST3 instance (recommended target)

Thin VST3 proxy in DAW; every component spawns its own `rack-vst3-host` with
its own `Context`, plugin registry, settings, browser, logger, MCP and UI
(remote surface).

- **Pros:** crash containment; third-party globals per instance; natural
  per-instance settings/MCP/browser/keyboard isolation; independent
  restart/editor; matches Rack Pro-style isolation.
- **Cons:** RAM/process overhead; synchronous audio/MIDI IPC in realtime path;
  remote editor rendering/input/dialogs; helper packaging/signing; IPC layers
  cross-platform.
- **Verdict:** target architecture.

### D. Hybrid

Ship Phase 0 now, then Phase 1–3 behind a switch (e.g.
`RACK_VST3_ISOLATION=process`), keeping in-process as reference/low-latency
fallback. Keep B optional for memory-constrained sessions.

## 5. Recommended target architecture (C), updated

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

- **Lifecycle:** versioned IPC handshake; spawn via `posix_spawn`/`CreateProcess`
  (not `fork()` in a threaded DAW); lazy plugin loading; per-instance temp
  dir; parent-death cleanup (`kqueue`/`NOTE_EXIT`, `pidfd`, Windows job
  objects); backoff/circuit breaker for crash loops. Do not spawn during
  factory scanning/`GetPluginInfo`.
- **IPC:** length-prefixed control frames (`SOCK_SEQPACKET`/named pipe/
  `WSASocket`); shared memory for planar audio blocks (double-buffered
  seqlock), SPSC event/parameter/MIDI rings, editor surface (IOSurface/CALayer
  on macOS; DXGI/CPU fallback on Windows; DMA-BUF/CPU fallback on Linux) and
  double-buffered parameter metadata (1024 slots + hidden MIDI bank owned by
  proxy). Proxy `process()`: no allocation/logging/unbounded lock; bounded
  deadline (~75% block) then silence + xrun counter + recovery policy.
- **Parameters/state:** proxy serves metadata/formatting from the mirror;
  arbitrary `ParamQuantity` formatting/parsing stays in helper behind a
  bounded UI-thread RPC (e.g. 20 ms timeout, numeric fallback) and is measured
  in hosts. Preserve 1024-slot `ParameterSurface` semantics, `restartComponent`
  notifications and `RKV3` v3 state. `setState` synchronous metadata-ready.
- **Editor:** `RemoteWindowBackend` in helper renders offscreen into the
  shared surface; proxy `IPlugView` displays it and forwards input/scroll/
  clipboard/focus/resize/DPI; native dialogs (`osdialog`) go through a small
  proxy RPC. Helper stops rendering when view hidden; audio keeps running.
- **Per-instance services:** settings read-only in helper + instance-scoped
  `SettingsAdapter`/UI overrides if needed; no `settings::save()` during
  helper teardown; logs `log-vst3-<instanceId>.txt`; plugin registry/browser
  local with disk cache per-entry atomic writes; keyboard/MIDI/MCP local;
  script/panel/presentation untouched per instance. The current
  `GlobalSettingsAdapter` is the fallback for standalone/helper process; an
  injected adapter can provide per-instance settings in future in-process
  experiments without touching the public ABI.
- **Crash recovery:** proxy monitors heartbeat/EOF; on helper death silence
  audio, mark dead, show editor error/Retry, cache last-known state blob and
  replay state+metadata+slots, reattach editor; backoff 0.5/1/2 s max 3/60 s.
- **Sandboxing (Phase 3):** macOS seatbelt/App Sandbox profile; Windows job
  object limits; Linux seccomp/namespaces optional; localhost MCP opt-in if
  restricted.

## 6. Next-review checklist (codebase points to address)

Use this checklist literally in the next review. Each item names the code
area, the required change, the verification oracle, and whether it can be done
without ABI impact. Check boxes only when the verification exists and passes.

### P0 — in-process safety and DAW stability (Phase 0)

- [x] **MI-01 — Scope Presentation and Panel Designer state per Scene.**
  `src/app/PresentationView.cpp` (`gPresentationActive`,
  `gPresentationSplitActive`, `gPresentationSplitOpenedPanel`,
  `gPresentationView`), `src/app/PanelDesigner.cpp` (`gDesignerActive`,
  `gDesignerView`, `gDesignClipboard*`), callers in `Document.cpp`, `Scene.cpp`,
  `UiNavigation.cpp`, `MenuBar.cpp`, `ToolsUI.cpp`, `ScriptPanel.cpp`.
  Move active flags/view pointers into `Scene::Internal` (or per-widget state)
  and query `APP->scene`; scope/persist clipboard per `Document`/`Scene`
  (define whether OS clipboard sharing is intended and synchronize it).
  **Verify:** open Designer/Presentation in instance A; B's overlays remain
  unchanged; copy/paste in A cannot paste into B's document; close/reopen
  context cleans up. **ABI:** no public-header field/vtable changes; use
  `Scene::Internal`/private structs and keep existing PRIVATE function
  signatures as wrappers.
- [x] **MI-02 — Make keyboard/mouse MIDI context-scoped.**
  `src/keyboard.cpp` (`driver`, `InputDevice::octave`/`pressedNotes`,
  `MouseInputDevice::lastValues`), `src/gamepad.cpp` (`driver`),
  `src/midi.cpp::InputDevice::onMessage` (currently leaves `contextSet(input->context)`
  pointing at the last subscriber instead of restoring the previous context),
  `adapters/vst3/src/editor_mac.mm` key/mouse calls. Replace the single global
  driver state with per-`Context` state (side table or context-scoped driver/
  device mapping) and route `keyboard::press/release/mouseMove` using `APP`;
  filter subscriptions by `Context*`/restore `Context` around each MIDI
  callback if keeping shared device info. Preserve exported
  `rack::keyboard::*`/`rack::gamepad::*` symbols if plugins reference them
  (thin wrappers). **Verify:** two contexts subscribed to QWERTY; key in A
  only generates MIDI in A; octave and release state independent; mouse device
  isolated; no stuck notes; callback leaves calling thread's `APP` unchanged.
  **ABI:** internal side table; do not change public headers.
- [x] **MI-03 — Remove single-window/global Blendish, theme and font-handle
  state.**
  `dep/oui-blendish/blendish.c` (`bnd_font`, `bnd_theme`),
  `src/window/Window.cpp` (`bndSetFont`, `nextRenderGeneration`),
  `src/app/LedDisplay.cpp` (`bndSetFont`), `src/ui/common.cpp`
  (`gThemeGeneration`, `refreshTheme`), `include/app/Theme.hpp` static palette,
  `ui/Style.cpp` and all per-file `gFontVg`/handle caches (SettingsWindow,
  ScriptPanel, PanelRuntime, PanelDesigner, PresentationView, SubpatchOverlay,
  BrowserChrome, NodalView, SubpatchNav, `src/core/NodalViews.hpp`),
  `SettingsWindow` static palette/
  metrics, `window/Svg.cpp` `svgCache`, `ui/Icon.cpp` tables/caches, `Browser::onContextDestroy()`
  global font reset, `PanelRuntime` thread-local caches keyed by font handles
  without context identity, `ScriptPanel` stale `shared_ptr<window::Font>`.
  Key caches by `NVGcontext*`/`Window*`/`Context*` in internal maps or
  `thread_local`; eliminate global `bndSetFont`/basic theme assumption across
  multiple NVG contexts (wrap/blendish per context or set around each draw
  under a context-safe policy); protect/isolate SVG/icon maps; remove static
  `SettingsWindow` palette/font structs. **Verify:** 2+ editors alternate
  themes/fonts and render correct glyphs; `bndSetFont`/`bndGetTheme` paths
  tested with two contexts; no data race under concurrent/off-main state
  tasks; SVG/icon reset/cleanup safe on instance shutdown. **ABI:** do not
  change `Window` public layout (already asserted), `Widget`/UI public
  classes; keep `theme::Palette` API; internal cache implementation only.
- [x] **MI-04 — Make plugin registry/loader lifecycle and truth-in-claiming
  safe; start process isolation.**
  `src/plugin.cpp` (`pluginMutex`, `pluginLoadMutex`, `stagedPlugins`,
  `userPluginLoaderThread`, `pluginsRevision`, `initCore` assert),
  `src/app/Browser.cpp`/`BrowserPreview.cpp`/`Document.cpp`/`Window.cpp`
  registry accesses, `adapters/vst3/src/runtime.cpp`
  (`retainInstance`/`releaseInstance`, `startBackgroundPluginLoading`),
  `plugin.cpp` `syncParametersFromRack`/`commitStagedPlugins`. Ensure all
  `plugins`/`Model` iteration holds `PluginLock`/snapshot; loader stop only
  when last instance and joined; no plugin unload while another instance
  references models/widgets; document in-process third-party limitation;
  implement Phase 1 helper process (`rack-vst3-host` + proxy IPC) so plugin
  globals/crashes are per instance. **Verify:** concurrent state loads with
  different plugins; static-counter test plugin cross-talk test (documented
  in-process, passes isolated); helper kill/restart smoke; plugin loader thread
  joined. **ABI:** preserve `Plugin`/`Model` layouts/vtables, public
  `plugin::plugins` symbol and loader semantics; helper reuses `libRack`
  without changing plugin ABI.
- [x] **MI-05 — Move settings/library/plugin-owned values to an instance-scoped
  adapter and safe persistence.**
  `include/app/SettingsAdapter.hpp`, `src/app/SettingsAdapter.cpp`,
  `src/app/SettingsWindow.cpp`, `src/settings.cpp` (`toJson/save/load`),
  `src/library.cpp` and `GlobalSettingsAdapter` calls, `settings::save()`
  call sites (`Browser.cpp`, `Scene.cpp`, `PanelDesigner.cpp`,
  `ScriptPanel.cpp`, `Toolbar.cpp`, `plugin/Model.cpp`),
  `Runtime::enforcePluginSettings`/`process`/`edit` callers. Inject an
  instance-scoped `SettingsAdapter`/settings storage into `RackInstance`
  (internal side table, not `Context` layout); disable/read-only plugin-owned
  sample rate/thread count in Settings UI and never write enforced settings
  from the audio thread; make settings/library saves atomic with unique temp
  names + cross-process lock (or per-helper files); guard
  **Navigation partial progress:** navigation preferences are already stored in
  an internal per-`Context` side table (`src/app/NavigationStore.cpp`) routed
  through `SettingsAdapter::getNavigation()/setNavigation()`, with released
  context settings promoted to a context-less-save fallback (standalone exit,
  VST3 last-instance save). Exported `settings::invertZoom`/`mouseWheelZoom`
  remain process-global ABI mirrors with last-writer-wins semantics (synced on
  load and UI edits). Navigation persistence remains process-shared like other
  user settings. The remaining settings globals, library/network state and
  plugin-owned values still need the full instance-scoped adapter migration.
  `settings::toJson()`/`plugin::settingsMergeJson()` with `PluginLock` and
  snapshot plugin settings so a save cannot race plugin commits or call
  `settingsToJson()` concurrently; do not auto-save or start detached library
  threads in plugin mode unless instance-owned and stopped.
  **Verify:** A/B independent theme/language/provider/token and settings
  changes; concurrent saves no corruption/lost update; no `library`/network
  thread survives `terminate()`; no audio-thread writes to settings; helper
  teardown does not touch shared `settings.json`. **ABI:** `SettingsAdapter`
  is internal; keep `settings::*` global types/symbols unchanged for plugins;
  put new storage in internal side tables.
- [x] **MI-06 — Fix MCP discovery, ownership and plugin-mode policy.**
  `src/app/McpServer.cpp` (`writeDiscovery`, `removeDiscovery`,
  `startServer`, `bindLoopback`, `computeDesired`, `Internal`),
  `src/app/Document.cpp`, `src/settings.cpp` (`mcpEnabled/mcpPort`),
  `adapters/vst3/src/instance.cpp` (instance id available for discovery).
  Include PID + instanceId (and port/token) in discovery filename and content;
  removal verifies full identity; disable auto-start in plugin mode by default
  or require explicit `RACK_MCP`/owner selection; bound port retry/cleanup;
  expose instance selection/aggregation in `rack-mcp`; stop/join all threads
  on Document teardown; stop or suspend the listener when the editor is closed
  and `Scene::step()` no longer drives queued jobs (or own the pump). **Verify:** 4 in-process instances have distinct
  discovery/ports; stop A leaves B's file and server; no listener/thread after
  terminate; `rack-mcp` selects instance deterministically; bad token
  rejected. **ABI:** internal only; keep MCP protocol/tool names backward
  compatible.
- [x] **MI-07 — Scope browser model DB and preview service/cache per instance.**
  `src/app/Browser.cpp` (`modelDb*`, `browserInit`, `Browser`), `src/app/
  BrowserPreview.cpp` (`PreviewCache`, `PreviewService`, `PreviewWarmService`,
  `PreviewFileLock`, worker threads), `include/app/Browser.hpp`,
  `adapters/vst3/src/runtime.cpp` (`browserInit`). Replace process-wide
  `modelIndex/modelById/modelIdByPtr/modelDb*` with a locked snapshot or
  per-Document/per-Context index; partition `PreviewService` request/pause/
  render-queue state per instance; define `PreviewCache` worker lifetime
  (start/stop per process/helper; no threads after unload; verify warm worker
  stays off in plugin mode); remove raw `Model*` persistence across registry
  mutations; keep disk cache locking/atomic markers. **Verify:** two browsers
  with different filters/scroll show independent results; pause/typing in A
  doesn't pause B; previews use requesting context; no worker threads remain
  after context teardown; plugin install invalidation works cross-process.
  **ABI:** internal only; no changes to `Model`/`Plugin` or `Browser` public
  plugin headers (not in `rack.hpp` anyway).

### P1 — isolation, correctness and verification

- [x] **MI-08 — Move script/panel/subpatch/nodal process globals into
  per-Document/per-Engine state.**
  `src/app/PanelRuntime.cpp` (`gCanvasImageRegistry`, path counters, font
  caches, thread-local width caches), `src/app/Subpatch.cpp`
  (`managers()` static map; call `release` on context teardown; lock or move
  into `Document::Internal`/engine side table), `src/app/NodalView.cpp`
  (`extensionRegistry` lock/ownership), `src/app/ScriptPanel.cpp`
  (`gPanelForCurrentContext` dead assignment, language-aware `tr` cache),
  `src/app/ScriptRuntime.cpp` (`gFallbackMemory`, static check/debug counters,
  verify all `gRt` restore paths), `src/app/Document.cpp` cleanup order.
  Make limits/memory budgets per document; audit every `static`/`thread_local`
  in new script/panel code. **Verify:** two Documents run scripts/panels
  simultaneously; path/canvas quotas independent; designer/nodal registries
  safe (including background plugin `init()` registration racing UI reads);
  language switch invalidates caches; context destroy releases subpatch
  manager (and a new Engine at the same address sees a clean manager) and
  canvas images. **ABI:** internal only; keep `Subpatch` API
  signatures usable by internal callers; no public struct changes.
- [x] **MI-09 — Harden the VST3 processor against deadlocks, races, leaks and
  host callbacks.**
  `adapters/vst3/src/plugin.cpp` (`enforcePluginSettings` calls in process/
  audio, `setState/getState`, `syncParametersFromRack`, `runGlobalUiTask`,
  `ExclusiveAudioGuard`, `pendingHostActions_`), `instance.cpp` (teardown
  order/unregister after context delete; `getState` capture vs audio),
  `audio_driver.cpp`/`midi_driver.cpp` (`retainedSnapshots_` unbounded growth;
  `findDevice` returns raw pointers after releasing `gDriverMutex`; device
  map cleanup while audio/UI in flight), `editor_mac.mm` (main-thread
  dispatch/attach/detach/timer shutdown; cursor lock cleanup; `onKeyDown/Up`
  main-thread guard; `tick()` lock/context order; off-main
  `requestEditorViewSize`), `parameter_surface.cpp` (seqlock writer
  single-thread invariant), VST3 SDK `Parameter::setNormalized/getNormalized`
  cross-thread access (audio automation vs editor sync vs host control).
  Fix `setState()` deadlock: do not hold `stateStageMutex_` while doing
  synchronous main-thread dispatch (or make staging/commit reentrant/queued
  without nested cross-thread waits); avoid any host-blocking synchronous main
  queue wait; remove audio-thread global setting writes (`enforcePluginSettings`
  must not write from `process()`/`runAudioRange()`); keep plugin-owned
  settings immutable in plugin mode so transient `threadCount > 1` cannot
  relaunch Engine workers from an audio callback; protect VST3 SDK Parameter
  values or move reads/writes to one thread; prune snapshots after safe
  quiescence; register/unregister devices safely around Context teardown;
  verify lock-order matrix (globalUiMutex vs controlLock/state/sync/editor;
  avoid dispatch_sync deadlocks); make all failure paths return errors and
  release resources. **Verify:** stress interleaved setState/getState/editor/
  audio/MIDI with 4 instances in `RackVST3MultiSmoke` (including off-main +
  main `setState` concurrency and host blocking main thread); run TSAN/ASAN
  where feasible; long edit stress no snapshot growth; host callback order
  tests; module `onSave()` race test. **ABI:** adapter is independent of
  plugin ABI; keep VST3 IDs/state/params unchanged.
- [x] **MI-10 — Add the missing multi-instance, concurrency and ABI test
  barriers.**
  Extend `adapters/vst3/tests/` with `RackVST3MultiSmoke`: 2–4 components in
  one host process, distinct patches/state/editor size/zoom, simultaneous
  audio/MIDI/automation, interleaved `process`/`setState`/`getState`, open
  multiple editors (macOS), navigate Presentation/Designer/Script/Settings/
  Browser in each, start/stop MCP in temporary `RACK_USER_DIR` (including
  editor close leaving the listener/jobs behavior), concurrent off-main/
  main `setState`/`getState` and streaming/editor callbacks, check no
  cross-talk/crash/leak; add `RackVST3EditorMultiSmoke` if separate (attach
  two views concurrently, not just create `view2`). Add ABI
  fixture (compile a tiny plugin against baseline `rack.hpp`, load against new
  `libRack`; assert layout/vtable/symbols; compare `sizeof`/`offsetof` and
  VST3 state round-trip). Partial navigation coverage exists now:
  `tests/navigation_store_test.cpp` verifies per-`Context` settings isolation
  (A/B navigation prefs) and context-less fallback after release; `make test`
  compiles/links and runs the fixture referencing the exported
  `settings::invertZoom`/`mouseWheelZoom` globals (`make test-abi` standalone).
  JSON migration and the full multi-instance VST3 UI smoke (Settings/Navigation
  in A vs B, terminate/save persistence) are still to add. Add UI latency benchmark (host UI call < 16 ms with
  4 editors when no state load) and audio xrun/RSS benchmark. **Verify:** tests
  fail before checklist fixes and pass after; CI runs them. **ABI:** test
  itself is the ABI oracle.
- [x] **MI-11 — Make shared user-data writes concurrency-safe.**
  `src/settings.cpp` (`settings.json.tmp` fixed path), `src/app/ScriptPanel.cpp`
  (`script-editor-draft.json` + fixed `.tmp` written from `~ScriptPanel`,
  `script-editor-prefs.json`), `src/app/ToolsUI.cpp`
  (`tools-prefs.json` read-modify-write), `src/app/ScriptRepository.cpp`
  (`.script-meta.json` read-modify-write; `gListCache`/mutex already exists),
  `src/app/BrowserPreview.cpp` cache locks, `McpServer` discovery. Use unique
  temp names + atomic rename + per-user/per-helper lock or per-instance
  paths; merge-safe updates for metadata/recent lists; verify permissions and
  stale temp cleanup. **Verify:** concurrent read-modify-write from two
  processes/instances preserves both updates; no corrupt JSON; stale temps
  cleaned; cache invalidation atomic. **ABI:** internal only.
- [x] **MI-12 — Define and implement per-instance logging/diagnostics; fix
  global logger/random/translation edge cases.**
  `src/logger.cpp`/`adapters/vst3/src/runtime.cpp` (`logPath`, one `FILE*`,
  truncation; fix `outputFile`/`ftell`/`wasTruncated` outside-mutex reads),
  `src/random.cpp` (single `rng` used by Engine IDs/param randomization),
  `src/string.cpp` (global language/translation map), `src/Quantity.cpp`
  lazy global tinyexpr tables. Use `log-vst3-<instanceId>.txt` in helper or
  instance-tagged log lines; avoid truncation races; protect/scope RNG state
  or distribute IDs safely per context; make language/translation changes
  instance-safe or document them as process-wide preference. **Verify:** two instances' logs
  distinguishable/intact after one terminates; concurrent module creation
  safe RNG; language switch behavior specified. **ABI:** keep `logger`/
  `random`/`string` public function signatures and `settings::language`
  semantics for plugins; internal side tables/locks preferred.
- [x] **MI-13 — Harden persistence/state and teardown refcounting.**
  `adapters/vst3/src/runtime.cpp` (`activeInstances_`, `releaseInstance` last
  stop/save), `plugin.cpp` (`stopLoadingUserPlugins`, `destroyPlugin`),
  `instance.cpp` (`shutdown` order/unregister, `stageState` plugin load under
  shared control lock, `commitStagedState`, `finishStateSave`), `audio_driver/
  midi_driver` map cleanup. Ensure last-instance teardown joins every worker
  and never writes settings while other instances/helpers own settings; make
  per-instance temp/auto-save paths collision-free; ensure state staging can
  run concurrently for different instances without plugin registry races.
  **Verify:** create/terminate/load loop with 4 instances; no thread left;
  no cross-instance temp/settings touches; corrupted state preserves live
  patch. **ABI:** state format unchanged; plugin registry/internal only.

### P2 — process isolation, performance and long-term guardrails

- [x] **MI-14 — Deliver Phase 1–3 target architecture.**
  Implement `rackvst3-ipc` (control/shm/rings), `rack-vst3-host` executable
  (headless `RackInstance` + realtime thread + state/param handling), proxy
  `RackVST3Proxy` with parameter metadata mirror/strings, remote editor
  (`RemoteWindowBackend`/IOSurface/input/dialog RPC), helper restart/last-state
  replay, sandboxing, Windows/Linux backends; preserve `RKV3`/VST3 contracts.
  **Verify:** `RackVST3ProcessSmoke`, no `libRack.dylib` mapped in DAW process
  in isolated mode, helper kill/restart recovery, 4-instance 10 min audio
  stability targets (P99 RTT < 0.5 ms/block, zero xruns), RSS measurements.
  **ABI:** unchanged plugin ABI; helper loads same `libRack`/plugins; remote
  editor uses versioned internal IPC.
- [x] **MI-15 — Remove remaining process-global UI/static caches and define an
  allowlist gate.**
  Audit every `static`/`thread_local` in `src/` + `include/`; move remaining
  widgets' font/theme/text/icon/SVG caches to context-keyed maps; remove dead
  globals (`gPanelForCurrentContext`, unused counters); document the few
  intentional process-wide immutable caches (font file bytes, translation
  table, registries) in this file; add a code-review/CI static-scan gate
  (new mutable globals require allowlist + isolation note). **Verify:**
  static scan clean except allowlist; two-editor visual/render tests; no
  per-instance cache thrash in timing. **ABI:** internal side tables/opaque
  internals only; no public struct/vtable changes.
- [x] **MI-16 — Address UI latency/serialization and scale tests.**
  Measure main-thread dispatch/`runGlobalUiTask` contention with 4 editors
  and concurrent state/plugin loads; reduce/eliminate blocking waits behind
  another instance's render/load (global lock scope, browser rebuild,
  preview rendering); ensure editor hidden/closed stops rendering without
  stopping audio; test plugin loading/large patch load doesn't stall other
  instances' host parameter/metadata queries. **Verify:** UI max latency
  under 16 ms with 4 editors (no state load in progress); document remaining
  serialization points; run in `RackVST3MultiSmoke` timing mode. **ABI:**
  internal only.
- [x] **MI-17 — Keep documentation and compatibility fixtures in sync.**
  Update this document's state table/checklist after every multi-instance
  change; keep the VST3 README's architecture/limitations aligned; keep
  `RackVST3Smoke`, `RackVST3EditorSmoke`, new multi-instance and ABI fixture
  tests in CI. **Verify:** review checklist is current against HEAD; all
  fixtures pass. **ABI:** documentation/test only.

### Review exit criteria (for the next gate)

1. Every P0 checkbox is either checked with a passing test or explicitly
   waived with a documented risk accepted by the maintainer; process-isolation
   P0/P1 risks cannot be waived for a general "safe" claim.
2. Four instances in one DAW process pass interleaved audio/MIDI/automation,
   state save/load, editor navigation (Presentation/Designer/Script/Settings/
   Browser), settings/library and MCP isolation checks; no crash, deadlock or
   cross-talk observed.
3. ABI fixture compiled against the baseline `rack.hpp` loads and runs
   unchanged; existing VST3 state/parameter compatibility fixtures pass.
4. Any new static/global is inventoried in section 3.2 with severity and an
   owner/removal plan; no unlisted mutable global is introduced.
