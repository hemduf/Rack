#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>

#include <cstdint>
#include <memory>
#include <vector>


namespace rack {
namespace plugin {
struct Model;
}
namespace app {


PRIVATE void browserInit();
/** Incrementally updates the search index after a model's custom keywords changed. */
PRIVATE void browserKeywordsChanged(plugin::Model* model);
/** Refreshes open browsers after favorite flags changed. */
PRIVATE void browserFavoritesChanged();
/** Sidebar layout helpers shared by Scene and the resize handle. */
PRIVATE float browserSidebarMaxWidth(float sceneWidth);
PRIVATE float browserSidebarWidth(float sceneWidth);
PRIVATE widget::Widget* browserCreate();
/** Loads or renders a module preview image synchronously (RGBA, premultiplied, top-down).
Compatibility only: UI hot paths should use the asynchronous request API below.
*/
PRIVATE bool getModulePreviewPixels(plugin::Model* model, int* width, int* height, std::vector<uint8_t>* pixels);

/** Result of an asynchronous module preview request. */
struct ModulePreviewResult {
	/** True if preview pixels are available. False with failed=true if the request failed. */
	bool ready = false;
	bool failed = false;
	/** True if the pixels came from a cached result rather than a fresh render. */
	bool fromCache = false;
	int width = 0;
	int height = 0;
	/** RGBA, premultiplied, top-down. Shared between requests for the same preview. */
	std::shared_ptr<std::vector<uint8_t>> pixels;
};

/** Starts an asynchronous module preview request.
Cache hits are loaded and decompressed by a worker thread; cache misses are
rendered on the UI thread during stepModulePreviews(), at most one per frame.
Returns 0 if the preview cannot be requested right now (invalid model, no window,
or request queue full). Callers should retry later on 0.
*/
PRIVATE uint64_t requestModulePreview(plugin::Model* model);
/** Polls an asynchronous preview request without blocking.
Returns false while pending. Returns true once complete and consumes the request:
check result->ready / result->failed. An unknown/completed requestId returns true
with failed=true. */
PRIVATE bool pollModulePreview(uint64_t requestId, ModulePreviewResult* result);
/** Cancels a pending request and releases its resources. Safe to call with 0. */
PRIVATE void cancelModulePreview(uint64_t requestId);
/** Polls completed worker loads and renders at most maxRenders (capped to 1)
cache misses on the UI thread for the current frame. Call once per frame while
previews are visible. */
PRIVATE void stepModulePreviews(int maxRenders = 1);
/** Runs the background preview cache indexing worker process. Standalone internal mode. */
PRIVATE bool browserPreviewWorkerRun();
/** Keeps the background preview cache service alive and processes plugin update notifications. */
PRIVATE void browserPreviewWarmTick();
/** Stops the background preview cache worker owned by this process. */
PRIVATE void browserPreviewShutdown();


} // namespace app
} // namespace rack
