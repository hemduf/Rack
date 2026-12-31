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
  autosave directory. The VST3 state (version 2) contains the patch archive
  (`patch::Manager::saveAutosave()` + `system::archiveDirectory`), the
  automation slot table (module/parameter per slot) and an `RKV3` header.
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

- **In-process** isolation only: a crash in a Rack module or plugin takes down
  the DAW; global variables in third-party Rack plugins remain shared between
  instances. True process isolation would require a VST3 proxy + helper
  process and a dedicated UI/IPC protocol; see
  [`MULTIINSTANCE.md`](MULTIINSTANCE.md) for the proposed solution and its
  phased plan.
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
