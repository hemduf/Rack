#pragma once
#include <jansson.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>


namespace rack {

namespace app {
struct RackWidget;
}


/** Internal patch/selection thumbnail API (not part of the plugin ABI).
Storage formats:
- Patch archive (.vcv): root entry "thumbnail.png" (PNG, generated <= 512x384,
  <= 512 KiB). Legacy "screenshot.png" entries are accepted as a read fallback.
- Selection (.vcvs): optional root JSON object
  "thumbnail": {
    "format": "png", "encoding": "base64",
    "width": W, "height": H, "data": "<base64 PNG>"
  }
  Older Rack versions and paste/load ignore this unknown root key.
*/
namespace thumbnail {


constexpr int THUMBNAIL_MAX_WIDTH = 512;
constexpr int THUMBNAIL_MAX_HEIGHT = 384;
constexpr size_t THUMBNAIL_MAX_BYTES = 512 * 1024;
/** Upper bounds accepted by validation (generated thumbnails are smaller). */
constexpr int THUMBNAIL_VALID_MAX_WIDTH = 1024;
constexpr int THUMBNAIL_VALID_MAX_HEIGHT = 1024;
constexpr size_t THUMBNAIL_VALID_MAX_PIXELS = 1024 * 1024;
/** Maximum JSON selection file read when retrieving a thumbnail. */
constexpr size_t SELECTION_FILE_MAX_BYTES = 16 * 1024 * 1024;


enum class RenderStatus {
	Ok,
	/** Renderer is available, but there is no content to draw. */
	Empty,
	/** No window/OpenGL context/renderer is available. */
	Unavailable,
};


/** Validates a PNG signature/IHDR/IEND chunk, pixel bounds and byte limit. */
bool validatePng(const std::vector<uint8_t>& data, int* width = NULL, int* height = NULL, std::string* error = NULL);

/** Renders the current patch's modules and cables on a clean background. */
RenderStatus renderPatchThumbnail(app::RackWidget* rack, std::vector<uint8_t>* pngOut,
                                  int* widthOut = NULL, int* heightOut = NULL, std::string* error = NULL);
/** Renders only the selected modules and cables between selected modules. */
RenderStatus renderSelectionThumbnail(app::RackWidget* rack, std::vector<uint8_t>* pngOut,
                                      int* widthOut = NULL, int* heightOut = NULL, std::string* error = NULL);

/** Writes validated PNG bytes atomically to <dir>/thumbnail.png. */
bool writePatchThumbnailToDir(const std::string& dir, const std::vector<uint8_t>& png, std::string* error = NULL);
/** Removes <dir>/thumbnail.png (and legacy screenshot.png) for an empty patch. */
bool clearPatchThumbnailInDir(const std::string& dir);

/** Captures the current patch and updates <autosavePath>/thumbnail.png.
Never throws. On empty content the stale thumbnail is cleared; when capture
is unavailable (headless/no window/editor off-thread) any existing thumbnail
is preserved. Returns true if the thumbnail file was written or cleared.
*/
bool savePatchThumbnail(app::RackWidget* rack, const std::string& autosavePath);

/** Reads a patch thumbnail from a .vcv path or archive bytes without loading
the patch into the engine. Falls back to legacy "screenshot.png".
*/
bool readPatchThumbnail(const std::string& patchPath, std::vector<uint8_t>* out, std::string* error = NULL);
bool readPatchThumbnailFromArchive(const std::vector<uint8_t>& archiveData, std::vector<uint8_t>* out, std::string* error = NULL);

/** Embeds a validated PNG as the optional root "thumbnail" object. */
bool embedSelectionThumbnail(json_t* rootJ, const std::vector<uint8_t>& png, std::string* error = NULL);
/** Reads a validated thumbnail from a selection JSON root (either helper form). */
bool readSelectionThumbnailFromJson(json_t* rootJ, std::vector<uint8_t>* out, std::string* error = NULL);
/** Parses a selection JSON string (e.g. clipboard JSON) with the 16 MiB bound
and reads its optional thumbnail. */
bool readSelectionThumbnailFromJsonString(const std::string& jsonText, std::vector<uint8_t>* out, std::string* error = NULL);
/** Reads a selection thumbnail from a .vcvs path or legacy/copy JSON. */
bool readSelectionThumbnail(const std::string& selectionPath, std::vector<uint8_t>* out, std::string* error = NULL);

/** Internal render hook: suppresses the red selection rectangle while drawing
a thumbnail without changing the persistent selection. Defined in RackWidget.cpp.
*/
void setSelectionOverlaySuppressed(app::RackWidget* rack, bool suppressed);


} // namespace thumbnail
} // namespace rack
