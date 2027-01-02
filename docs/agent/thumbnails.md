# Patch and selection thumbnails

Every saved patch (`.vcv`) and module selection (`.vcvs`) can carry a compact
visual thumbnail of its Rack content. Thumbnails are self-contained, bounded
and safe to ignore: older Rack builds still load patches and selections with
the extra data, and existing files without thumbnails still load normally.

## Storage formats

### Patch archives (`.vcv`)

- Entry: `thumbnail.png` at the archive root (the on-disk autosave path is
  `<autosave>/thumbnail.png`).
- Encoding: PNG, RGBA, opaque theme background, content fit within
  `512×384` pixels preserving aspect ratio, at most `512 KiB`.
- Content: only the patch's modules, lights, plugs and cables on a clean
  background matching the active UI theme (dark/light/HD contrast); no menu
  bar, toolbar, browser, popup or OS chrome.
- Legacy fallback: when `thumbnail.png` is absent, retrieval also accepts a
  legacy root `screenshot.png` entry (old Rack full-window screenshots) if it
  passes PNG validation with relaxed bounded limits (up to 2 MiB,
  2048×2048, 4 MiPx). `thumbnail.png` itself stays capped at 512 KiB and
  1024×1024 / 1 MiPx on read.

`patch::Manager::save()` writes the thumbnail after `saveAutosave()` and
before archiving. The VST3 adapter (`RackInstance::captureStateForSave()`,
used by `RKV3` v1/v2/v3 state) does the same inside the per-instance autosave
directory, so the thumbnail is included in the VST3 state archive when a
visible editor GL context is active on the capture thread. State format
versions and fields are unchanged; the archive simply contains an optional
entry that older states never had.

When no thumbnail can be captured (headless mode, no `Window`/OpenGL context,
hidden VST3 editor, or `getState()` called off the editor render thread), an
existing thumbnail loaded from the patch/state is preserved; saving never
deletes it. Saving an empty patch while rendering is available removes the
stale thumbnail. `cleanAutosave()` only prunes stale module storage
directories and never removes `thumbnail.png`.

### Selections (`.vcvs`)

- Optional root JSON key `"thumbnail"` next to the existing `"modules"` and
  `"cables"` arrays:

  ```json
  "thumbnail": {
    "format": "png",
    "encoding": "base64",
    "width": 63,
    "height": 384,
    "data": "iVBORw0KGgo..."
  }
  ```

- The PNG obeys the same bounds as patch thumbnails. Base64 text is limited
  before decoding and validated (format, encoding, padding, PNG signature,
  IHDR/IEND, dimensions, byte limit) when read.
- Only currently selected modules (including modules belonging to selected
  subpatches) are rendered, plus complete cables whose two endpoint modules
  are selected. Selection highlight rectangles, hover states and incomplete
  cables are not drawn; the actual selection is restored/unchanged.
- `RackWidget::loadSelection()`, clipboard paste and older Rack versions ignore
  the unknown root key and paste modules/cables exactly as before. Legacy
  `.vcvs` files without `"thumbnail"` remain valid.
- `RackWidget::copyClipboardSelection()` also embeds the optional thumbnail in
  the clipboard selection JSON when a renderer is available; clipboard paste
  ignores it, and `readSelectionThumbnailFromJson()` can retrieve it from any
  selection JSON root.
- The file size is bounded by the PNG limit plus the selection JSON (the read
  API refuses selection files larger than 16 MiB).

## Rendering

Implemented in `src/Thumbnail.cpp` (internal, not part of the plugin ABI):

- Uses the current `window::Window` OpenGL context and NanoVG with a private
  offscreen framebuffer (like `Window::capturePNG`); it never captures the OS
  desktop and never mutates persistent UI state. Selection overlay, hovered
  widget, GL FBO/viewport/clear color/pack alignment, Blendish context and
  the previous GLFW context are saved and restored.
- Module panels are drawn through the normal widget `draw`/`drawLayer`
  paths, scaled by the fit transform. Exiting cached panel framebuffers are
  reused instead of invalidated at thumbnail scale (per-window
  `window::internal::isOffscreenThumbnailRender()` flag), so saving does not
  recompute every SVG panel; genuinely dirty/new framebuffers still render.
- Content bounds are computed from module boxes plus cable endpoints/curve
  apex and padded; dimensions preserve aspect ratio and are clamped to
  `THUMBNAIL_MAX_WIDTH × THUMBNAIL_MAX_HEIGHT` (`512×384`). If the encoded
  PNG exceeds `THUMBNAIL_MAX_BYTES` (`512 KiB`) capture fails safely and the
  prior thumbnail is kept.
- State is per `Window`/`RackWidget`; no process-global mutable thumbnail
  state is added (multi-instance safe, `APP`/Context-local).

## Retrieval API

Declared in `src/thumbnail_internal.hpp` (`rack::thumbnail` namespace, links
against `libRack` as an internal symbol). Free functions, no public class
layout/vtable changes:

```cpp
// PNG validation: signature, IHDR, IEND, dimensions (<=1024x1024, <=1 MiPx),
// byte limit (<=512 KiB).
bool validatePng(const std::vector<uint8_t>& data,
                 int* width = NULL, int* height = NULL, std::string* error = NULL);

// Render (requires current Context with window/GL and APP->scene->rack).
enum class RenderStatus { Ok, Empty, Unavailable };
RenderStatus renderPatchThumbnail(app::RackWidget* rack, std::vector<uint8_t>* pngOut,
                                  int* width = NULL, int* height = NULL, std::string* error = NULL);
RenderStatus renderSelectionThumbnail(app::RackWidget* rack, std::vector<uint8_t>* pngOut,
                                      int* width = NULL, int* height = NULL, std::string* error = NULL);

// Capture current patch and write/clear <autosavePath>/thumbnail.png safely.
bool savePatchThumbnail(app::RackWidget* rack, const std::string& autosavePath);
bool writePatchThumbnailToDir(const std::string& dir, const std::vector<uint8_t>& png,
                              std::string* error = NULL);
bool clearPatchThumbnailInDir(const std::string& dir);

// Patch retrieval without loading the patch into the engine. Reads only the
// requested tar(.zst) entry (bounded by 512 KiB), validates PNG.
bool readPatchThumbnail(const std::string& patchPath, std::vector<uint8_t>* out,
                        std::string* error = NULL);
bool readPatchThumbnailFromArchive(const std::vector<uint8_t>& archiveData,
                                   std::vector<uint8_t>* out, std::string* error = NULL);

// Selection JSON embed/retrieve (legacy files return false with an error).
bool embedSelectionThumbnail(json_t* rootJ, const std::vector<uint8_t>& png,
                             std::string* error = NULL);
bool readSelectionThumbnailFromJson(json_t* rootJ, std::vector<uint8_t>* out,
                                    std::string* error = NULL);
bool readSelectionThumbnailFromJsonString(const std::string& jsonText,
                                          std::vector<uint8_t>* out, std::string* error = NULL);
bool readSelectionThumbnail(const std::string& selectionPath, std::vector<uint8_t>* out,
                            std::string* error = NULL);
```

Archive extraction uses `rack::system::extractArchiveEntry()` declared in
`src/system_internal.hpp`, which streams a tar.zst archive with libarchive,
ignores leading `./` in entry names, rejects non-regular entries, enforces a
maximum entry size before reading and never throws.

## Script and MCP integration

The retrieval API is exposed through the Document model, AngelScript and MCP.

### Document RPC methods (`Document::dispatchCall`)

- `thumbnail.patch`
  - Args: `path` (optional string `.vcv`), `includeData` (optional bool, default
    `true`).
  - With no path, renders the current patch with
    `renderPatchThumbnail(APP->scene->rack, ...)`. With a path, calls
    `readPatchThumbnail(path, ...)` (streams the archive entry, never loads the
    patch). Path reads require `privileged` and reject paths longer than 4096
    bytes or containing NUL. In-memory rendering is allowed unprivileged.
  - Returns `{ok:true, source:"rendered"|"file", format:"png",
    mimeType:"image/png", width, height, bytes, data?, path?}` (`data` is base64
    only when `includeData` is true). Read-only; never pushes history/undo.
  - Fails with `Rack window is unavailable` when there is no GL window/Context,
    or with a clear error for a missing/invalid thumbnail or empty patch.
- `thumbnail.selection`
  - Args: `source` (`"current"|"file"|"clipboard"`, default `"current"`),
    `path` (`.vcvs` for `source:"file"`), `includeData` (default `true`).
  - `current` renders selected modules/cables and fails when the selection is
    empty or no window is available. `file` calls `readSelectionThumbnail`
    (bounded 16 MiB JSON, 512 KiB PNG). `clipboard` reads
    `APP->window->getClipboardString()` bounded to 16 MiB and calls
    `readSelectionThumbnailFromJsonString`. `file` and `clipboard` require
    `privileged`. Response shape matches `thumbnail.patch` with
    `source:"rendered"|"file"|"clipboard"`. Read-only; never changes the
    selection or history.
- Module/parameter metadata: `modules.get`/`modules.list` include
  `monad:{linked:false}` or the linked monad info; parameter JSON includes
  `monadShared` (see [`monadic_modules.md`](../monadic_modules.md)).

Selection save/load (`selection.save` / `selection.load`) are not exposed as
separate RPC/tools; writing `.vcvs` uses the existing Rack save-selection UI and
pasting uses the existing selection paste (read-only thumbnail retrieval works
from saved files and clipboard JSON).

### AngelScript API

- `string Rack::patchThumbnail(const string &in path = "") const` — calls
  `thumbnail.patch` with `includeData=true` and returns base64 PNG. A `path`
  read is privileged; refused inside panel callbacks
  (`"Thumbnails are not allowed in panel callbacks"`). Errors raise a script
  exception.
- `string Rack::selectionThumbnail(const string &in source = "current", const string &in path = "") const`
  — calls `thumbnail.selection`; `"file"`/`"clipboard"` are privileged;
  refused inside panel callbacks; errors raise.
- Both are read-only (no history entries). See
  [`scripting-api.md`](scripting-api.md) for the entries.

### MCP tools

- `rack_get_patch_thumbnail` — schema `{path?:string, includeData?:boolean}`
  (default `includeData:true`), `readOnly:true`, `destructive:false`. Calls
  `thumbnail.patch` and formats the result with `screenshotToolResult`:
  `content` has a text metadata item plus an `image` item (PNG) when
  `includeData` is true, and `structuredContent` is the full payload.
- `rack_get_selection_thumbnail` — schema
  `{source?:"current"|"file"|"clipboard", path?:string, includeData?:boolean}`,
  same flags and result formatting, calling `thumbnail.selection`.

Security notes: path reads are bounded and never load a patch; the clipboard
source requires an explicit call; the AngelScript wrappers reject panel
callbacks and current-content rendering safely errors when no GL window is
available. In VST3, thumbnails are captured from the per-instance editor
context when one is available; headless/off-thread captures preserve the prior
thumbnail.

## Tests

- `tests/thumbnail_test.cpp` (`make build/tests/thumbnail_test`): PNG
  validation/bounds, selection JSON embed/read/legacy round-trip, patch
  archive entry write/read/legacy `screenshot.png`, corrupt/oversized/missing
  entry rejection, legacy v1 plain-JSON patch fallback, headless no-op
  preservation, and PNG bytes preserved.
- `tests/thumbnail_render_test.cpp`
  (`make test-thumbnail-render`, run by `make test` and skipped with a notice
  only if GLFW/OpenGL window creation is unavailable): creates a hidden GLFW window,
  a real Core-module patch with a cable, and validates rendered patch and
  selection thumbnails (dimensions, bounds, non-background content, clean
  corners, determinism), `.vcv`/`.vcvs` retrieval, panel framebuffer cache
  reuse, selection paste compatibility, patch save/load round-trip, headless
  save preserving the prior thumbnail, and empty-patch clearing.
