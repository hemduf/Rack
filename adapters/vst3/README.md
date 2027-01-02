# Rack VST3 adapter

VST3 adapter for Rack (`v2` branch), in a separate project that modifies as
little of the Rack core as possible.

The adapter code lives in `adapters/vst3/` and is built by its own
`CMakeLists.txt` in C++17 (the VST3 SDK 3.8.1 requires C++17, while Rack stays
on C++11). It links against `libRack`, and the `.vst3` bundle embeds `libRack`
and the Rack resources (`res/`, `Core.json`, `template.vcv`, `cacert.pem`,
`translations/`, optionally `Fundamental-*.vcvplugin`).

## Prerequisites

- Rack built (`libRack.dylib` / `libRack.so` / `libRack.dll`):
  ```sh
  make dep
  make -j libRack.dylib
  ```
- VST3 SDK **3.8.1 or newer**, including its `base`, `cmake`, `pluginterfaces`
  and `public.sdk` submodules:
  ```sh
  git clone --recurse-submodules --depth 1 --branch v3.8.1_build_84 \
      https://github.com/steinbergmedia/vst3sdk.git dep/vst3sdk
  ```
  (or point `VST3SDK_DIR` at an existing copy).

## Building

From the Rack repository root:

```sh
make vst3 VST3SDK_DIR=/path/to/vst3sdk
# or:
cmake -S adapters/vst3 -B adapters/vst3/build \
      -DRACK_DIR="$PWD" \
      -DRACK_LIB="$PWD/libRack.dylib" \
      -DRACK_RESOURCES_DIR="$PWD" \
      -DVST3SDK_DIR="$PWD/dep/vst3sdk"
cmake --build adapters/vst3/build --target RackVST3 -j
```

The bundle is produced at `adapters/vst3/build/VST3/Release/RackVST3.vst3`.
On macOS, copy it to `~/Library/Audio/Plug-Ins/VST3/` (or use
`adapters/vst3/install.sh`, which safely replaces an installed bundle).

To make the default `template.vcv` patch also load Fundamental modules, place
a `Fundamental-*.vcvplugin` package in the Rack root (or point
`RACK_RESOURCES_DIR` at the `Contents/Resources` directory of an existing Rack
installation). Without that package, the template starts with Core modules
only.

For a quick test with an existing Rack installation, `RACK_LIB` and
`RACK_RESOURCES_DIR` can point at
`/Applications/VCV Rack 2 Free.app/Contents/Resources` (or
`/Volumes/T7/Applications/...`), provided `libRack` contains the adapter
additions (`Window::Backend` constructor, clipboard support).

## Multi-instance in a DAW

The adapter already manages one `rack::Context` per instance (engine, patch,
scene, automation, editor, `RKV3` state), but `libRack`, the plugin registry,
the browser, settings, the MIDI keyboard and the UI mutex remain
process-global services. The architecture proposal (audit, options, VST3 proxy
+ per-instance helper process, audio/parameter/editor IPC, migration plan and
acceptance criteria) is in [`MULTIINSTANCE.md`](MULTIINSTANCE.md).

In-process hardening in the adapter:

- **Lifecycle/refcount:** a component reserves an active-instance slot before
  initialization begins, so a concurrent last-instance teardown cannot stop
  shared services under an initializing instance. Last-instance release only
  joins the background plugin loader (outside the instance mutex) and never
  calls `settings::save()`, so plugin overrides are not written into the
  user's standalone `settings.json`.
- **Plugin-owned settings:** `Runtime::enforcePluginSettings()` is called only
  at initialization/control boundaries (editor ticks/events), never from
  `process()` or `runAudioRange()`. Plugin-owned values (`sampleRate`,
  `threadCount`, `headless`, `isPlugin`, `autosaveInterval`,
  `autoCheckUpdates`) are not mutated from the audio thread. Core code should
  also keep the Settings UI engine controls read-only in plugin mode (until
  then the adapter reasserts the values at UI control boundaries).
- **MCP:** disabled by default in plugin mode (even if standalone
  `settings.json` has `mcpEnabled: true`); opt-in via the Settings toggle or
  `RACK_MCP` / `RACK_MCP_PORT` environment variables.
- **State:** `setState()` stages extraction/JSON/plugin loading with a shared
  control lock into a unique per-instance staging directory, releases all
  locks before marshaling the commit to the main thread, and serializes
  commits/saves with the per-instance state mutex inside the main task.
  `getState()` pauses audio only for capture (`ExclusiveAudioGuard`) and runs
  archive compression outside UI/global/audio-exclusive locks (archive calls
  are serialized across instances). `RKV3` v3 (header + archive + slot
  bindings + view state) is unchanged; v1/v2 blobs still load.
- **Parameters:** the audio thread updates only an atomic per-slot normalized
  mirror and Rack's parameter surface; VST3 SDK `Parameter` objects are
  synchronized under a mutex on control/editor threads and updated from the
  mirror on parameter sync. `getParamNormalized()` returns the consistent
  latest mirror value.
- **Editor:** AppKit/editor callbacks are main-thread guarded; editor ticks
  take the per-instance UI lock and `ContextGuard` before parameter refresh;
  off-main `requestEditorViewSize()` defers to the main run loop while holding
  a view reference; active views are refcounted around host state/terminate
  calls; `RackInstance::editorInstance()` uses an atomic live pointer.
- **Drivers:** audio/MIDI device registry entries are weak/shared references
  (driver lookups return a live `shared_ptr`), devices are unregistered and
  quiesced before their `Rack::Context` is destroyed, and subscriber
  snapshots keep only the latest snapshot instead of growing a retained
  history.

## Process isolation (MI-14)

In addition to the in-process adapter (`RackVST3.vst3`), the build produces an
opt-in process-isolated bundle **`RackVST3Isolated.vst3`** with the same VST3
class IDs/parameter/state contract and a thin proxy in the DAW process that
does not link `libRack`. Every component instance spawns its own
`rack-vst3-host` helper (bundled in `Contents/MacOS`) with its own
`libRack`, plugin registry, browser, MCP, settings, logger
(`log-vst3-<proxyPid>-<id>.txt`) and OpenGL offscreen editor surface:

```sh
cmake --build adapters/vst3/build --target RackVST3Isolated RackVST3ProcessSmoke -j

RACK_USER_DIR=$(mktemp -d) adapters/vst3/build/RackVST3ProcessSmoke \
    adapters/vst3/build/VST3/Release/RackVST3Isolated.vst3
```

The helper receives audio/MIDI/automation blocks through double-buffered
shared memory with a bounded per-block deadline (silence + xrun counter on
timeout), while state/parameter/editor operations use a versioned local
socket RPC. On macOS the helper applies a default-on seatbelt sandbox profile
(`RACK_VST3_SANDBOX=0` disables it; localhost MCP networking allowed,
arbitrary outbound networking requires `RACK_VST3_SANDBOX_ALLOW_NETWORK=1`).
A watchdog detects helper death or a stale heartbeat, backs off and restarts
it, replays the cached last-known `RKV3` state and parameter mirror, and
reopens the remote editor; the proxy editor shows an error/recovery overlay
while a helper is unavailable. Remote editor surfaces render at the display
content scale (Retina 2x, capped at 4096x3072 pixels) for crisp rendering,
and the proxy keeps displaying the last complete frame while a new frame is
being written or a helper restarts (no placeholder flashes/flicker). `RackVST3ProcessSmoke` also opens 4 remote
editors and measures UI latency (<16 ms budget), runs a real-time soak with
`--soak-seconds N` / `RACK_VST3_SOAK_SECONDS=N` (600 = 10-minute target) and
reports block latency percentiles, zero-xrun status and DAW/helper RSS. See
[`MULTIINSTANCE.md`](MULTIINSTANCE.md) section 3.5 for the allowlist, static
global scan gate (`tests/static_global_scan.py`) and residual platform notes.

## Tests

The test executables are optional CMake targets (not part of the default
build) and expect the built `.vst3` bundle path as their argument:

```sh
cmake --build adapters/vst3/build --target \
    RackVST3Smoke RackVST3EditorSmoke RackVST3MultiSmoke RackVST3StateFixture -j

RACK_USER_DIR=$(mktemp -d) adapters/vst3/build/RackVST3Smoke \
    adapters/vst3/build/VST3/Release/RackVST3.vst3
RACK_USER_DIR=$(mktemp -d) adapters/vst3/build/RackVST3EditorSmoke \
    adapters/vst3/build/VST3/Release/RackVST3.vst3
RACK_USER_DIR=$(mktemp -d) adapters/vst3/build/RackVST3StateFixture \
    adapters/vst3/build/VST3/Release/RackVST3.vst3
adapters/vst3/build/RackVST3MultiSmoke \
    adapters/vst3/build/VST3/Release/RackVST3.vst3
```

- `RackVST3Smoke`: parameter/MIDI automation, audio rendering and state
  round-trip.
- `RackVST3EditorSmoke`: editor attach, per-instance editor size restore and
  two concurrently attached editors.
- `RackVST3MultiSmoke`: three components in one process, two attached
  editors, distinct parameters/editor sizes/states, cross-instance state
  load, off-main and main-thread concurrent `setState`/`getState`, interleaved
  audio/MIDI/automation, MCP default-off/start/stop in a private
  `RACK_USER_DIR`, and settings-file non-persistence on teardown.
- `RackVST3StateFixture`: stable VST3 class UIDs, 1024+2080 parameter/MIDI
  mapping contract, `RKV3` v1/v2/v3 compatibility, v3 view-state round-trip
  and corrupt-state rejection without destroying the live patch.
- `RackVST3ProcessSmoke`: process-isolated bundle — 4 proxy components and 4
  helpers, no `libRack` mapped in the DAW process, per-helper logs, zero-xrun
  interleaved audio, state round-trip, remote editor frames, `SIGKILL` crash
  recovery/state replay and clean helper termination.

## Architecture

- `src/runtime.cpp`: **process-level** Rack services, initialized once and
  lazily when the first component is created (never during scanning): VST3
  bundle asset paths, settings, logger, plugin registry, virtual audio/MIDI
  drivers, theme. `network::init()` is called once, but `library::init()`
  (detached update thread) is not started. `settings::autosaveInterval = 0`,
  `settings::sampleRate = 0`, `settings::threadCount = 1`,
  `settings::headless = true` and `settings::isPlugin = true` are forced for
  plugin mode.
- `src/instance.cpp`: one Rack `Context` per VST3 instance (engine, scene,
  patch manager, history, MIDI loopback), with a per-instance temporary
  autosave directory. The VST3 state (`RKV3` version 3; v1/v2 still decode)
  contains the patch archive (`patch::Manager::saveAutosave()` +
  `system::archiveDirectory`), the automation slot table (module/parameter per
  slot), per-instance view state (editor size, zoom, scroll offset) and an
  `RKV3` header. When a visible editor GL context is active on the capture
  thread, the archive includes an optional `thumbnail.png` content thumbnail
  (same format as standalone `.vcv` files; see `docs/agent/thumbnails.md`);
  headless/off-thread captures preserve any previously loaded thumbnail and
  never change the `RKV3` layout.
- `src/audio_driver.cpp`: virtual Rack audio driver (`ID -13`, device `VST3`)
  per `Context`. The device exposes 18 inputs (16 main channels + 2 sidechain
  channels) and 16 outputs. `VCV Audio` modules in the patch are automatically
  rewritten to use this driver when the patch/state is loaded.
- `src/midi_driver.cpp`: virtual Rack MIDI driver (`ID -13`, device `VST3`)
  per `Context`. VST3 events (notes, poly pressure, SysEx, and CC/pitch
  bend/aftertouch via `IMidiMapping`) are injected into Rack MIDI modules;
  Rack MIDI outputs are sent back to the VST3 output event bus.
- `src/parameter_surface.cpp`: automation surface for **all parameters of all
  modules**, Rack Pro style. A fixed pool of 1024 VST3 slots (ParamIDs
  `0..1023`) is exposed; each bounded module parameter gets a free slot. Slots
  of removed modules are released and reused by new modules: a DAW automation
  clip stays attached to the ParamID and becomes inactive, then can control an
  arbitrary new parameter if the slot is reused (same behavior and same warning
  as Rack Pro). Module/parameter changes trigger
  `restartComponent(kParamTitlesChanged | kParamValuesChanged)`. The editor
  watches Rack values and sends `beginEdit`/`performEdit`/`endEdit` to the DAW
  for automation recording and DAW MIDI learn; the processor applies VST3
  parameter changes to Rack parameters.
- `src/plugin.cpp`: `SingleComponentEffect` (processor + controller in one
  object, compatible with VST3 "single component" mode). Two classes are
  registered in the factory: `Rack VST3` (`Fx`) and `Rack VST3 Instrument`
  (`Instrument|Synth`). Buses: multichannel main input (7.1 by default,
  negotiable 1..16 channel arrangements), stereo auxiliary sidechain input
  (`kAux`), multichannel main output, and 16-channel MIDI input and output.
  Audio-thread automation updates an atomic per-slot mirror plus Rack's
  parameter surface; SDK `Parameter` values are synchronized on control/
  editor threads under a mutex. State commits/saves are serialized per
  instance and marshaled to the main thread without holding locks across the
  dispatch.
- `src/editor_mac.mm`: native macOS `IPlugView` editor (`NSOpenGLView` +
  Rack NanoVG). It does not go through GLFW: the OpenGL context is owned by the
  view, mouse/keyboard events are translated to Rack's `EventState`, and an
  `NSTimer` drives `Window::step()` on the main run loop. Other platforms
  compile `editor_other.cpp` (no editor yet).
- `include/window/Window.hpp` / `src/window/Window.cpp`: adds an optional
  `Window::Backend` and clipboard methods so Rack can draw into a host view
  without GLFW. `widget/event.cpp` avoids GLFW key-name calls in plugin mode.

## Sidechain and multichannel

The virtual audio device exposes channels `0..15` on the main input and
`16..17` on the sidechain. In a `VCV Audio 2` module, choose input offset `16`
(device menu) to receive the sidechain. A `VCV Audio 16` module can also be
used for the main bus (16 channels). Inputs/outputs outside active buses are
silent.

## MIDI

- Notes, note off, poly pressure and SysEx enter through the VST3 event bus.
- CC, pitch bend and channel aftertouch go through `IMidiMapping` (16
  channels × 128 CC + aftertouch + pitch bend). This requires a bank of 2080
  internal parameters marked `kIsHidden` (IDs starting at `0x10000`), which are
  not part of the 1024 module automation slots.
- For DAW MIDI learn (mapping a physical MIDI control to a module parameter),
  simply enable MIDI learn in the DAW and move/click the parameter in the Rack
  window: the change is reported to the host via `performEdit` on the
  corresponding slot.
- Rack MIDI outputs use VST3 events (`NoteOn/Off`, `PolyPressure`,
  `LegacyMIDICCOutEvent` for CC/pitch bend/aftertouch).

## Known limitations

- **In-process fallback (`RackVST3.vst3`):** a crash in a Rack module or
  plugin still takes down the DAW and third-party plugin globals remain shared.
  Use the process-isolated `RackVST3Isolated.vst3` (+ `rack-vst3-host`) for
  crash containment and per-instance plugin state; see
  [`MULTIINSTANCE.md`](MULTIINSTANCE.md) for the allowlist and residual
  cross-platform/sandboxing notes.
- Only one copy of `libRack` and one Rack version per process. Existing
  `.vcvplugin` plugins that reference `/tmp/Rack2/libRack.*` are loaded via the
  existing Rack mechanism; the bundle must contain `libRack` in
  `Contents/Resources`.
- Rack's hardware audio/MIDI drivers (RtAudio/RtMidi) are not registered in
  plugin mode; only the VST3 driver, MIDI loopback and the QWERTY keyboard are
  available. Sidechain and multichannel go through the VST3 buses.
- `settings::threadCount` is forced to 1 (no Rack workers created from the DAW
  audio callback).
- Reported latency: 0 (Rack modules do not expose latency).
- Native macOS editor only in this first version.
- Parameters are exposed through a pool of 1024 slots; beyond that, parameters
  of modules added later cannot be automated until a slot is released (same as
  Rack Pro). Slot names/assignments are refreshed from the editor; without an
  open editor, they are re-read when state is loaded.
