# Audio analysis and monitor components

Rack exposes real-time audio measurements to AngelScript and presentation /
group panels through `rack.audio`. Analysis runs off the audio thread and
publishes immutable snapshots, so scripts and panels never block the real-time
audio engine.

## Conventions

- Audio voltages use Rack's `Core Audio` convention: **±10 V = full scale
  (0 dBFS)**. `dBFS = 20 * log10(|v| / 10 V)`; silence is clamped to −120 dBFS.
- Loudness follows ITU-R BS.1770-4 / EBU R128 (K-weighting + gating).
  `momentary` = 400 ms, `short-term` = 3 s, `integrated` uses −70 LUFS absolute
  and −10 LU relative gating.
- One named `AudioSource` taps a single module output port. Multiple panels and
  scripts can share the same source.
- The audio thread only appends samples to preallocated SPSC rings. A worker
  thread runs FFT / envelope / loudness / stereo analysis and swaps immutable
  snapshots. Script callbacks and panels only read published snapshots.

## Script API

`rack.audio` is available in console scripts, `onTick` scripts, `buildPanel`,
and panel callbacks. Source creation/release and configuration methods
(`source`, `release`, `set*`, `resetIntegrated`) are rejected from draw
callbacks; reading `snapshot()` is always allowed.

```angelscript
void main() {
    // AudioSource is a value handle. Names are unique per document.
    AudioSource src = rack.audio.source("vca", 5592770251209570, 0, "mono");
    src.setWaveform(4096);
    src.setLevels();
    src.setLoudness();
    src.setSpectrum(2048, 0.6);          // FFT size, smoothing (0..0.95)
    src.setSpectrogram(2048, 128, 64, 0.3); // FFT, columns, rows, smoothing
    src.setStereo();                     // stereo source required

    AudioSnapshot@ s = src.snapshot();   // null until the first snapshot is built
    if (s !is null && s.valid) {
        println("peak " + s.peakDb + " dBFS, rms " + s.rmsFastDb);
        println("LUFS M/S/I " + s.momentaryLufs + " / " + s.shortTermLufs + " / " + s.integratedLufs);
        println("peak bin " + s.spectrumPeakHz + " Hz " + s.spectrumPeakNote);
    }
}
```

`rack.audio` also exposes `release(name)`, `exists(name)` and `sourceCount`.

### Channel modes

`mono`, `left`, `right`, `mid` (`(L+R)/2`), `side` (`(L-R)/2`), `stereo`.
A stereo source captures the first two channels of the tapped port. `mid` and
`side` derive from two channels when available.

### Source state and limits

- Limits per document: 16 active sources, 32 allocated sources, FFT sizes
  1024/2048/4096/8192/16384 for spectrum and 1024..8192 for spectrogram.
- Source names are unique; re-declaring the same name for another module/port
  is an error returned to the script.
- A removed module or port makes the source report `valid = false` with an
  `error`; snapshots held by scripts remain safe.
- The engine sample rate can change at runtime; analysis filters and FFT
  buffers are reset automatically.

### `AudioSnapshot` fields

- Identity/state: `valid`, `stale`, `ageMs`, `sequence`, `epoch`,
  `engineFrame`, `sampleRate`, `channels`, `droppedSamples`, `discontinuity`,
  `error`, `sourceName`.
- Waveform: `hasWaveform`, `waveformCount`, `waveformSample(i)`,
  `waveformRms`, `waveformMin`, `waveformMax`, `waveformFrequencyHz`,
  `waveformTriggerFound`.
- Levels: `hasLevels`, `peak`, `peakDb`, `peakHoldDb`, `rmsFastDb`,
  `rmsSlowDb`, `clipped`.
- Loudness: `hasLoudness`, `momentaryLufs`, `shortTermLufs`,
  `integratedLufs`, `integratedDurationMs`, `integratedActiveBlocks`,
  `integratedGatedBlocks`, `lufsRmsFastDb`, `lufsRmsSlowDb`, `lufsPeakDb`,
  `lufsClipped`.
- Spectrum: `hasSpectrum`, `fftSize`, `binCount`, `binDb(i)`, `binHz(i)`,
  `spectrumPeakHz`, `spectrumPeakDb`, `spectrumPeakNote`.
- Spectrogram: `hasSpectrogram`, `spectrogramColumns`, `spectrogramRows`,
  `spectrogramFftSize`, `spectrogramCellDb(col, row)`,
  `spectrogramColumnWrite`, `spectrogramFrames`.
- Stereo: `hasStereo`, `stereoAvailable`, `stereoPointCount`,
  `stereoPointX(i)`, `stereoPointY(i)`, `correlation`, `corrLow`, `corrMid`,
  `corrHigh`, `width`, `balance`.

## Panels and Panel Designer

Audio monitors are first-class components in presentations and group panels.
The scripted API is:

```angelscript
void buildPanel(Panel@ p) {
    rack.audio.source("vca", 5592770251209570, 0, "mono");
    Component@ scope = p.addAudioView("oscilloscope", "scope", 20, 20, 320, 140, "vca");
    scope.trigger = "zero-crossing";
    scope.cycles = 2;

    Component@ spec = p.addAudioView("spectrum", "spec", 360, 20, 320, 140, "vca");
    spec.fftSize = 2048;
    spec.scale = "log";
    spec.smoothing = 0.5;
    spec.displayMode = "both";
    spec.overlay = "dbhznote";
}
```

Component kinds: `oscilloscope`, `waveform`, `spectrum`, `spectrogram`,
`loudness`, `vu`, `stereometer`. Group panels may tap any output port of the
patch, not only their subpatch subtree.

Common component properties: `audioSource`, `fftSize`, `scale` (log / linear /
mel), `smoothing`, `displayMode` (both / bars / line / integrated / momentary /
short-term / rms-fast / rms-slow), `trigger` (free / zero-crossing /
pitch-follow), `cycles` (1..8), `colorMode` (static / rgb / multiband),
`orientation` (horizontal / vertical), `tilt`, `historyColumns`, `calDb`,
`overlay` (none / peak / note / freq / dbhznote), `peakHistory`,
`waveformLoop`, `waveformSpeed`.

In the WYSIWYG Designer, audio kinds appear in the component toolbar after the
built-in kinds. Adding one creates or reuses a named audio source (the
component `source` and optional `moduleId` / `portId` / `channelMode` args are
stored in the design `audioSources[]` table). The inspector's **Source** picker
lists every module output port in the patch (presentation and group panels),
and exposes the main analysis options.

### Design JSON

```json
{
  "version": 2,
  "audioSources": [
    { "name": "vca", "moduleId": 5592770251209570, "portId": 0,
      "portName": "Channel", "channelMode": "mono" }
  ],
  "views": [
    { "name": "Main", "components": [
      { "name": "scope", "kind": "oscilloscope", "label": "OUTPUT",
        "x": 20, "y": 20, "w": 360, "h": 140, "source": "vca",
        "trigger": "zero-crossing", "cycles": 2 },
      { "name": "loud", "kind": "loudness", "label": "LOUDNESS",
        "x": 400, "y": 20, "w": 260, "h": 100, "source": "vca",
        "displayMode": "all" }
    ] }
  ]
}
```

The generated `buildPanel` script calls `rack.audio.source(...)` for each
entry in `audioSources`, then `p.addAudioView(...)` and assigns the audio
component properties. Adding an audio component in the designer without an
existing source creates an unbound entry; use the inspector **Source** picker
(whole patch, including group panels) to bind it to a real module output.

MCP: `rack_design_add_component` / `rack_design_update_component` accept the
audio kinds and the fields above (plus `moduleId`, `portId`, `channelMode` when
auto-creating a source).
